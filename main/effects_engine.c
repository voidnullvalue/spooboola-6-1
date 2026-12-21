#include "effects_engine.h"

#include <math.h>
#include <string.h>
#include "controller.h"
#include "ddp_model.h"
#include "ddp_service.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "audio_engine.h"

#define EFFECTS_NAMESPACE "spoo_fx"
#define EFFECTS_KEY "settings_v1"
#define EFFECTS_VERSION 1u
#define RENDER_MS 33u
#define HEAT_CELLS 24u

static SemaphoreHandle_t lock;
static struct effects_settings settings;
static struct effects_status stats;
static uint8_t heat[HEAT_CELLS];
static uint8_t pixels[DDP_MAX_PIXELS * 3];
static uint32_t rng;
static uint32_t started_ms;
static uint32_t last_render_ms;

static const char *const names[EFFECT_COUNT] = {
    "Off", "Abyss", "Reactor", "Cyberpunk", "Inferno", "Glacier",
    "Black Mass", "Hyperspace", "Acid Trip", "Christmas", "Nebula",
    "Thunderstorm", "Miami Vice", "Aurora", "Ocean", "Lava",
    "Polyrhythm", "Orbital", "Pendulum", "Living Machine",
    "Call and Response", "Entropy", "Heartbeat", "Eclipse",
    "Disco Classic", "Fire", "Bassquake", "Deathpact", "Frequency Split",
    "Drop Detector", "Industrial", "Synthwave", "Ambient Reactive",
    "Disco Classic (Audio)", "Audio Fire",
};

static uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t prng(void) { rng = rng * 1664525u + 1013904223u; return rng; }
static float clampf(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float wave(float phase) { return 0.5f + 0.5f * sinf(phase); }

const char *effects_name(uint8_t effect)
{
    return effect < EFFECT_COUNT ? names[effect] : "Unknown";
}

const char *effects_mode_name(uint8_t mode)
{
    static const char *const modes[] = {"manual", "autonomous", "audio", "external", "off"};
    return mode <= EFFECTS_MODE_OFF ? modes[mode] : "unknown";
}

static void defaults(struct effects_settings *s)
{
    memset(s, 0, sizeof(*s));
    s->version = EFFECTS_VERSION;
    s->mode = EFFECTS_MODE_MANUAL;
    s->brightness = 850; s->speed = 500; s->fixture_mask = 0xffff;
    s->fuel = 650; s->cooling = 350; s->turbulence = 550; s->wind = 250;
    s->spark = 260; s->flame = 850; s->movement = 500; s->temperature = 700;
    s->sensitivity = 600; s->attack = 700; s->decay = 350;
    s->frequency_response = 700; s->silence_fallback = 1;
    s->cycle_seconds = 0;
    s->seed = 0x53504f4fu;
    s->palette[0] = 0x03051a; s->palette[1] = 0x124e89; s->palette[2] = 0x00d5ff;
    s->palette[3] = 0xa500ff; s->palette[4] = 0xffffff;
}

static bool valid(const struct effects_settings *s)
{
    if (s->version != EFFECTS_VERSION || s->mode > EFFECTS_MODE_OFF ||
        s->effect >= EFFECT_COUNT || s->fire_preset > FIRE_HELLFIRE ||
        s->brightness > 1000 || s->speed > 1000 || s->fixture_mask == 0 ||
        s->fuel > 1000 || s->cooling > 1000 || s->turbulence > 1000 ||
        s->wind > 1000 || s->spark > 1000 || s->flame > 1000 ||
        s->movement > 1000 || s->temperature > 1000 || s->sensitivity > 1000 ||
        s->attack > 1000 || s->decay > 1000 || s->frequency_response > 1000 ||
        s->silence_fallback > 1 || s->cycle_seconds > 3600)
        return false;
    return true;
}

static void color(uint8_t *p, uint32_t rgb, float level)
{
    level = clampf(level);
    p[0] = (uint8_t)(((rgb >> 16) & 255u) * level + .5f);
    p[1] = (uint8_t)(((rgb >> 8) & 255u) * level + .5f);
    p[2] = (uint8_t)((rgb & 255u) * level + .5f);
}

static void palette(uint8_t *p, const struct effects_settings *s, float position, float level)
{
    position = clampf(position) * 4.0f;
    unsigned a = (unsigned)position;
    if (a > 3) a = 3;
    float f = position - a;
    uint32_t ca = s->palette[a], cb = s->palette[a + 1];
    uint32_t r = ((ca >> 16 & 255u) * (1-f) + (cb >> 16 & 255u) * f);
    uint32_t g = ((ca >> 8 & 255u) * (1-f) + (cb >> 8 & 255u) * f);
    uint32_t b = ((ca & 255u) * (1-f) + (cb & 255u) * f);
    color(p, (r << 16) | (g << 8) | b, level);
}

static void fire_preset_apply(struct effects_settings *s)
{
    static const uint16_t v[][7] = {
        {350, 720, 180,  40,  70, 300, 250}, {560, 480, 350,  80, 150, 570, 350},
        {650, 400, 550, 120, 260, 760, 580}, {800, 280, 700, 180, 390, 950, 760},
        {900, 180, 850, 420, 540,1000, 900}, {1000,80,1000, 600, 760,1000,1000},
    };
    const uint16_t *p = v[s->fire_preset];
    s->fuel=p[0]; s->cooling=p[1]; s->turbulence=p[2]; s->wind=p[3];
    s->spark=p[4]; s->flame=p[5]; s->movement=p[6];
}

static void render_fire(const struct effects_settings *s, float t, float audio,
                        uint8_t fixture, uint8_t *out)
{
    /* A one-dimensional advection field is intentionally shared, but every
     * optical assembly reads a different phase/height from it. */
    unsigned n = HEAT_CELLS;
    unsigned cool = (unsigned)(s->cooling / 28u + 1u);
    for (unsigned i = 0; i < n; ++i) {
        unsigned drop = prng() % (cool + 1u);
        heat[i] = heat[i] > drop ? heat[i] - drop : 0;
    }
    for (unsigned i = n - 1; i > 1; --i) {
        unsigned turbulence = (prng() % (2u + s->turbulence / 180u));
        unsigned from = i > turbulence ? i - turbulence : 0;
        heat[i] = (uint8_t)((heat[i - 1] + heat[from] + heat[i - 2]) / 3u);
    }
    unsigned sparks = (s->spark + (unsigned)(audio * 500.0f)) / 80u;
    for (unsigned k = 0; k < sparks; ++k)
        if ((prng() % 1000u) < s->spark + (unsigned)(audio * 400.0f)) {
            unsigned cell = prng() % 5u;
            unsigned add = 80u + prng() % (110u + s->fuel / 5u);
            heat[cell] = heat[cell] + add > 255 ? 255 : heat[cell] + add;
        }
    if ((prng() % 1800u) < s->turbulence / 2u + (unsigned)(audio * 700.0f))
        heat[prng() % 8u] = 255; /* sparse flare-up */
    unsigned shift = (unsigned)(t * (0.35f + s->wind / 850.0f) + fixture * 5) % n;
    unsigned h = heat[(shift + fixture * 3u) % n];
    float x = h / 255.0f;
    uint32_t c;
    if (s->temperature < 350) c = x < .55f ? 0xff4a16 : 0xffa35b;
    else if (s->temperature > 800) c = x < .45f ? 0xcf0714 : x < .78f ? 0xff5d08 : 0xffe0a1;
    else c = x < .33f ? 0x4c0710 : x < .72f ? 0xff2800 : 0xffa000;
    color(out, c, x * s->flame / 1000.0f);
}

static void render_fixture(const struct effects_settings *s, uint8_t id, float t,
                           const struct audio_status *audio, uint8_t *out)
{
    const float phase = (float)id * 1.618f;
    const float a = audio->level / 1000.0f;
    const float bass = audio->bass / 1000.0f;
    const float mid = audio->mid / 1000.0f;
    const float high = audio->treble / 1000.0f;
    float q = wave(t + phase), r = wave(t * .71f - phase * 1.7f);
    uint8_t effect = s->effect;
    if (effect == EFFECT_FIRE || effect == EFFECT_AUDIO_FIRE || effect == EFFECT_INFERNO) {
        render_fire(s, t, effect == EFFECT_AUDIO_FIRE ? a : 0, id, out); return;
    }
    switch (effect) {
    case EFFECT_ABYSS: color(out, 0x001d6e, .10f + .55f*q*q); break;
    case EFFECT_REACTOR: color(out, q > .85f ? 0xffffff : 0x00ff90, .15f + .85f*q); break;
    case EFFECT_CYBERPUNK: color(out, q > .5f ? 0xff008c : 0x00cfff, .25f + .7f*r); break;
    case EFFECT_GLACIER: color(out, 0x76eaff, .15f + .75f*q*q); break;
    case EFFECT_BLACK_MASS: color(out, q > .94f ? 0x6a00ff : 0x08000f, q > .94f ? 1 : .08f); break;
    case EFFECT_HYPERSPACE: palette(out, s, fmodf(t * .22f + id *.19f, 1), q*q); break;
    case EFFECT_ACID_TRIP: color(out, q > .66f ? 0xd6ff00 : r > .5f ? 0x00ff5a : 0xff00d9, .35f+.65f*q); break;
    case EFFECT_CHRISTMAS: color(out, (id + (unsigned)(t*2)) % 3 ? 0xda001b : 0x00a842, .3f+.7f*q); break;
    case EFFECT_NEBULA: color(out, r > .62f ? 0xd400ff : 0x16104f, .12f+.72f*q); break;
    case EFFECT_THUNDERSTORM: color(out, q > .985f ? 0xe8f4ff : 0x14203a, q > .985f ? 1 : .18f+.25f*r); break;
    case EFFECT_MIAMI_VICE: color(out, id & 1 ? 0xff4aa2 : 0x22dfff, .25f+.7f*q); break;
    case EFFECT_AURORA: color(out, r > .55f ? 0x00f5a0 : 0x316cff, .18f+.68f*q); break;
    case EFFECT_OCEAN: color(out, 0x008cdb, .12f+.72f*(q*.7f+r*.3f)); break;
    case EFFECT_LAVA: color(out, q > .7f ? 0xff3d00 : 0x7d0800, .2f+.75f*r); break;
    case EFFECT_POLYRHYTHM: color(out, 0xffffff, .08f+.78f*wave(t*1.0f+phase)*wave(t*1.41f-phase)); break;
    case EFFECT_ORBITAL: color(out, id == ((unsigned)(t*1.6f)%4) ? 0xb5f5ff : 0x092d66, id == ((unsigned)(t*1.6f)%4) ? 1 : .18f); break;
    case EFFECT_PENDULUM: color(out, 0xffa000, powf(q, 6)); break;
    case EFFECT_LIVING_MACHINE: color(out, q > .82f ? 0xffffff : 0x00b85a, .12f+.78f*r); break;
    case EFFECT_CALL_AND_RESPONSE: color(out, ((unsigned)(t*1.3f)&1) == (id&1) ? 0xff2a00 : 0x004dff, .2f+.75f*q); break;
    case EFFECT_ENTROPY: palette(out, s, (prng() & 1023u) / 1023.0f, .1f+.7f*q); break;
    case EFFECT_HEARTBEAT: color(out, 0xff001d, powf(wave(t*2.0f), 18)+.05f); break;
    case EFFECT_ECLIPSE: color(out, 0xff7b00, fmaxf(0, q-.55f)*2.1f); break;
    case EFFECT_DISCO_CLASSIC: color(out, (id%3)==0?0xff0044:(id%3)==1?0x00ff9d:0x0066ff, q>.72f?1:.06f); break;
    case EFFECT_BASSQUAKE: color(out, 0xff1700, .06f+.94f*bass); break;
    case EFFECT_DEATHPACT: color(out, high > mid ? 0xffffff : 0x6f00ff, .08f+.9f*(a > .18f ? a : q*.2f)); break;
    case EFFECT_FREQUENCY_SPLIT: color(out, id%3==0?0xff1200:id%3==1?0x00ffb0:0x1666ff, .08f+.85f*(id%3==0?bass:id%3==1?mid:high)); break;
    case EFFECT_DROP_DETECTOR: color(out, 0xffffff, audio->beat ? 1 : .04f+.25f*a); break;
    case EFFECT_INDUSTRIAL: color(out, q > .78f ? 0xff8a00 : 0x24313b, .2f+.75f*(audio->transient/1000.0f)); break;
    case EFFECT_SYNTHWAVE: color(out, id&1?0xff008f:0x1aa7ff, .12f+.85f*(.35f*a+.65f*q)); break;
    case EFFECT_AMBIENT_REACTIVE: palette(out, s, fmodf(.15f+t*.025f+id*.16f,1), .12f+.75f*a); break;
    case EFFECT_AUDIO_DISCO: color(out, id%3==0?0xff0070:id%3==1?0xffe000:0x00d5ff, audio->beat?1:.08f+.45f*a); break;
    default: color(out, 0, 0); break;
    }
}

static void render_task(void *arg)
{
    (void)arg;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        struct effects_settings s;
        xSemaphoreTake(lock, portMAX_DELAY); s = settings; xSemaphoreGive(lock);
        uint32_t now = millis();
        bool active = s.enabled && (s.mode == EFFECTS_MODE_AUTONOMOUS || s.mode == EFFECTS_MODE_AUDIO);
        if (active) {
            if (s.cycle_seconds && now - started_ms >= s.cycle_seconds * 1000u) {
                uint8_t first = s.mode == EFFECTS_MODE_AUDIO ? EFFECT_BASSQUAKE : EFFECT_ABYSS;
                s.effect = first + prng() % (s.mode == EFFECTS_MODE_AUDIO ? 9u : 25u);
                started_ms = now; stats.transitions++;
                xSemaphoreTake(lock, portMAX_DELAY); settings.effect = s.effect; xSemaphoreGive(lock);
            }
            struct audio_status audio; audio_status_get(&audio);
            memset(pixels, 0, sizeof(pixels));
            struct ddp_config map; ddp_config_get(&map);
            float t = (now - started_ms) * (.0012f + s.speed * .000008f);
            for (unsigned i = 0; i < DDP_MAX_MAPS; ++i) {
                if (!map.maps[i].enabled || map.maps[i].pixel >= DDP_MAX_PIXELS || !(s.fixture_mask & (1u << i))) continue;
                render_fixture(&s, (uint8_t)i, t, &audio, pixels + map.maps[i].pixel * 3u);
                for (unsigned c=0;c<3;c++) pixels[map.maps[i].pixel*3u+c] =
                    (uint8_t)(pixels[map.maps[i].pixel*3u+c] * s.brightness / 1000u);
            }
            uint16_t duties[PROTOCOL_CHANNEL_COUNT] = {0};
            uint32_t mask = ddp_map_frame(&map, pixels, duties) & ~DDP_LASER_MASK;
            /* Motor movement is a separate, smoothed optical texture. */
            for (unsigned i=0;i<DDP_MOTORS;i++) if (map.motors[i].output < DDP_MOTORS) {
                if (s.movement == 0)
                    continue;
                float move = .25f + .75f*wave(t*(.7f+i*.13f)+i);
                if (s.effect == EFFECT_FIRE || s.effect == EFFECT_AUDIO_FIRE || s.effect == EFFECT_INFERNO)
                    move = .25f + .75f*(heat[(i*5u)%HEAT_CELLS]/255.0f);
                uint16_t demand = (uint16_t)(map.motors[i].minimum +
                    (map.motors[i].maximum-map.motors[i].minimum) * move * s.movement / 1000u);
                duties[map.motors[i].output] = demand; mask |= 1u << map.motors[i].output;
            }
            (void)controller_procedural_apply(mask, duties);
            xSemaphoreTake(lock, portMAX_DELAY); stats.frames++; stats.running = true; xSemaphoreGive(lock);
        } else {
            xSemaphoreTake(lock, portMAX_DELAY); stats.running = false; xSemaphoreGive(lock);
        }
        last_render_ms = now;
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(RENDER_MS));
    }
}

void effects_engine_init(void)
{
    lock = xSemaphoreCreateMutex(); defaults(&settings);
    nvs_handle_t nvs;
    if (nvs_open(EFFECTS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        struct effects_settings saved; size_t len=sizeof(saved);
        if (nvs_get_blob(nvs, EFFECTS_KEY, &saved, &len)==ESP_OK && len==sizeof(saved) && valid(&saved)) settings=saved;
        nvs_close(nvs);
    }
    rng = settings.seed ? settings.seed : esp_random(); started_ms = millis();
}

esp_err_t effects_engine_start(void)
{
    return xTaskCreate(render_task, "spoo_effects", 6144, NULL, 3, NULL)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void effects_settings_get(struct effects_settings *out) { xSemaphoreTake(lock,portMAX_DELAY); *out=settings; xSemaphoreGive(lock); }
void effects_status_get(struct effects_status *out) { xSemaphoreTake(lock,portMAX_DELAY); *out=stats; out->settings=settings; out->next_cycle_ms=settings.cycle_seconds ? started_ms+settings.cycle_seconds*1000u : 0; xSemaphoreGive(lock); }

esp_err_t effects_settings_save(const struct effects_settings *next)
{
    if (!valid(next)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs; esp_err_t err=nvs_open(EFFECTS_NAMESPACE,NVS_READWRITE,&nvs);
    if (err != ESP_OK) return err;
    err=nvs_set_blob(nvs,EFFECTS_KEY,next,sizeof(*next)); if(err==ESP_OK) err=nvs_commit(nvs); nvs_close(nvs);
    if(err==ESP_OK) { xSemaphoreTake(lock,portMAX_DELAY); settings=*next; rng=next->seed?next->seed:rng; xSemaphoreGive(lock); }
    return err;
}

esp_err_t effects_activate(uint8_t effect, uint8_t mode)
{
    if (effect >= EFFECT_COUNT || (mode != EFFECTS_MODE_AUTONOMOUS && mode != EFFECTS_MODE_AUDIO && mode != EFFECTS_MODE_OFF)) return ESP_ERR_INVALID_ARG;
    struct effects_settings s; effects_settings_get(&s); s.effect=effect; s.mode=mode; s.enabled=mode!=EFFECTS_MODE_OFF;
    if (effect==EFFECT_FIRE || effect==EFFECT_AUDIO_FIRE || effect==EFFECT_INFERNO) fire_preset_apply(&s);
    esp_err_t err=effects_settings_save(&s);
    if (err==ESP_OK) {
        ddp_release(true);
        controller_set_effect(LIGHT_EFFECT_OFF,0,0,100);
        if (mode == EFFECTS_MODE_OFF) controller_procedural_release(true);
        started_ms=millis();
    }
    return err;
}

esp_err_t effects_random(void)
{
    struct effects_settings s; effects_settings_get(&s);
    uint8_t start=s.mode==EFFECTS_MODE_AUDIO?EFFECT_BASSQUAKE:EFFECT_ABYSS;
    uint8_t count=s.mode==EFFECTS_MODE_AUDIO?9:25; s.effect=start+prng()%count;
    return effects_settings_save(&s);
}

void effects_manual_takeover(void) { controller_procedural_release(true); xSemaphoreTake(lock,portMAX_DELAY); settings.mode=EFFECTS_MODE_MANUAL; settings.enabled=0; xSemaphoreGive(lock); }
void effects_external_takeover(bool active) { if(active) { controller_procedural_release(true); xSemaphoreTake(lock,portMAX_DELAY); settings.mode=EFFECTS_MODE_EXTERNAL; settings.enabled=0; xSemaphoreGive(lock); } }
