#include "audio_engine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

/* The task is always present so enabling diagnostics cannot starve networking.
 * It does not claim an ADC unit while no verified microphone pin is selected. */
#define AUDIO_BLOCK 96
#define AUDIO_RATE 1000.0f

static SemaphoreHandle_t lock;
static struct audio_status state;
static uint16_t sensitivity = 600, attack = 700, decay = 350;
static uint32_t revision;

#define AUDIO_NAMESPACE "spoo_audio"
#define AUDIO_KEY "config_v1"
struct audio_saved { uint8_t version, enabled; int8_t gpio; uint16_t sensitivity, attack, decay; };

static float band(const int16_t *x, float hz)
{
    float coeff = 2.0f * cosf(2.0f * (float)M_PI * hz / AUDIO_RATE);
    float q0=0, q1=0, q2=0;
    for (unsigned i=0;i<AUDIO_BLOCK;i++) { q0=coeff*q1-q2+x[i]; q2=q1; q1=q0; }
    return sqrtf(fmaxf(0, q1*q1+q2*q2-coeff*q1*q2)) / (AUDIO_BLOCK * 2048.0f);
}

static uint16_t clamp1000(uint32_t value)
{
    return value > 1000u ? 1000u : (uint16_t)value;
}

static void update_gate_metrics_locked(uint16_t raw, uint16_t rising_edges,
                                       uint16_t samples, bool level)
{
    uint16_t old = state.level;
    uint16_t smooth = raw > old ?
        (uint16_t)(old + ((uint32_t)(raw - old) * attack) / 1000u) :
        (uint16_t)(old - ((uint32_t)(old - raw) * decay) / 1000u);
    state.transient = raw > old ? raw - old : 0;
    if (state.samples == 0 || raw < state.noise_floor)
        state.noise_floor = raw;
    else if (raw <= state.noise_floor + 20u)
        state.noise_floor = (uint16_t)(((uint32_t)state.noise_floor * 31u + raw) / 32u);
    state.level = smooth;
    state.beat = state.transient > 60u && raw > state.noise_floor + 35u;
    state.silence = !level && raw <= state.noise_floor + 25u;
    /* PA11 has no spectral data.  These are a documented one-band fallback
     * for effects that require a per-fixture magnitude. */
    state.bass = smooth;
    state.mid = smooth;
    state.treble = smooth;
    state.samples += samples;
    state.calibrated = state.samples >= 20000u;
    (void)rising_edges;
}

static void audio_task(void *arg)
{
    (void)arg; uint32_t local_revision=0; adc_oneshot_unit_handle_t unit=NULL;
    adc_channel_t channel=0; int16_t samples[AUDIO_BLOCK];
    for (;;) {
        struct audio_status requested; uint16_t local_sens, local_attack, local_decay; uint32_t r;
        xSemaphoreTake(lock, portMAX_DELAY);
        requested=state; local_sens=sensitivity; local_attack=attack; local_decay=decay; r=revision;
        xSemaphoreGive(lock);
        if (r != local_revision) {
            if (unit) { adc_oneshot_del_unit(unit); unit=NULL; }
            local_revision=r; requested.available=false; requested.calibrated=false;
            if (requested.enabled && requested.input_gpio >= 0 && requested.input_gpio != 3 && requested.input_gpio != 4) {
                adc_unit_t adc_unit;
                if (adc_oneshot_io_to_channel(requested.input_gpio,&adc_unit,&channel)==ESP_OK && adc_unit==ADC_UNIT_1 &&
                    adc_oneshot_new_unit(&(adc_oneshot_unit_init_cfg_t){.unit_id=ADC_UNIT_1},&unit)==ESP_OK &&
                    adc_oneshot_config_channel(unit,channel,&(adc_oneshot_chan_cfg_t){.atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_12})==ESP_OK)
                    requested.available=true;
                else if (unit) { adc_oneshot_del_unit(unit); unit=NULL; }
            }
            xSemaphoreTake(lock,portMAX_DELAY); state.available=requested.available; state.calibrated=false; xSemaphoreGive(lock);
        }
        if (!unit) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        int32_t mean=0;
        for (unsigned i=0;i<AUDIO_BLOCK;i++) {
            int raw=0; if(adc_oneshot_read(unit,channel,&raw)!=ESP_OK) raw=2048;
            samples[i]=(int16_t)raw; mean+=raw; vTaskDelay(pdMS_TO_TICKS(1));
        }
        mean/=AUDIO_BLOCK; float sum=0;
        for (unsigned i=0;i<AUDIO_BLOCK;i++) { samples[i]-=mean; sum+=abs(samples[i]); }
        float envelope=sum/(AUDIO_BLOCK*2048.0f);
        float lo=band(samples,63), mi=band(samples,188), hi=band(samples,375);
        xSemaphoreTake(lock,portMAX_DELAY);
        uint16_t raw=(uint16_t)fminf(1000, envelope*1000*local_sens/500.0f);
        uint16_t old=state.level; uint16_t smooth=raw>old ? (old+(raw-old)*local_attack/1000u) : (old-(old-raw)*local_decay/1000u);
        state.transient=raw>old ? raw-old : 0;
        state.beat=state.transient>120 && raw>state.noise_floor+60;
        if (raw < state.noise_floor || state.noise_floor==0) state.noise_floor=(state.noise_floor*31u+raw)/32u;
        state.level=smooth; state.bass=(uint16_t)fminf(1000,lo*16000); state.mid=(uint16_t)fminf(1000,mi*16000); state.treble=(uint16_t)fminf(1000,hi*16000);
        state.silence=state.level <= state.noise_floor+15; state.calibrated=state.samples > AUDIO_BLOCK*20u; state.samples+=AUDIO_BLOCK;
        xSemaphoreGive(lock);
    }
}

void audio_engine_init(void)
{
    lock=xSemaphoreCreateMutex(); memset(&state,0,sizeof(state)); state.input_gpio=-1; state.silence=true;
    nvs_handle_t nvs; struct audio_saved saved; size_t len=sizeof(saved);
    if (nvs_open(AUDIO_NAMESPACE,NVS_READONLY,&nvs)==ESP_OK) {
        if (nvs_get_blob(nvs,AUDIO_KEY,&saved,&len)==ESP_OK && len==sizeof(saved) && saved.version==1 &&
            saved.gpio>=AUDIO_INPUT_FACTORY_GATE && saved.gpio<=21 && saved.sensitivity<=1000 && saved.attack<=1000 && saved.decay<=1000) {
            state.enabled=saved.enabled!=0; state.input_gpio=saved.gpio;
            sensitivity=saved.sensitivity; attack=saved.attack; decay=saved.decay; revision=1;
        }
        nvs_close(nvs);
    }
    xTaskCreate(audio_task,"spoo_audio",4096,NULL,2,NULL);
}
void audio_status_get(struct audio_status *out) { xSemaphoreTake(lock,portMAX_DELAY); *out=state; xSemaphoreGive(lock); }
esp_err_t audio_engine_configure(bool enabled,int8_t gpio,uint16_t sens,uint16_t atk,uint16_t dec)
{
    if (gpio < AUDIO_INPUT_FACTORY_GATE || gpio > 21 || sens>1000 || atk>1000 || dec>1000) return ESP_ERR_INVALID_ARG;
    struct audio_saved saved={.version=1,.enabled=enabled,.gpio=gpio,.sensitivity=sens,.attack=atk,.decay=dec};
    nvs_handle_t nvs; esp_err_t err=nvs_open(AUDIO_NAMESPACE,NVS_READWRITE,&nvs);
    if(err!=ESP_OK) return err;
    err=nvs_set_blob(nvs,AUDIO_KEY,&saved,sizeof(saved)); if(err==ESP_OK) err=nvs_commit(nvs); nvs_close(nvs);
    if(err!=ESP_OK) return err;
    xSemaphoreTake(lock,portMAX_DELAY); state.enabled=enabled; state.input_gpio=gpio; state.available=false; state.calibrated=false; state.samples=0; sensitivity=sens; attack=atk; decay=dec; revision++; xSemaphoreGive(lock);
    return ESP_OK;
}

bool audio_engine_factory_gate_enabled(void)
{
    bool enabled;
    xSemaphoreTake(lock, portMAX_DELAY);
    enabled = state.enabled && state.input_gpio == AUDIO_INPUT_FACTORY_GATE;
    xSemaphoreGive(lock);
    return enabled;
}

void audio_engine_digital_submit(uint16_t samples, uint16_t high_samples,
                                 uint16_t rising_edges, bool level)
{
    if (samples == 0)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (state.enabled && state.input_gpio == AUDIO_INPUT_FACTORY_GATE) {
        uint16_t density = clamp1000(((uint32_t)high_samples * 1000u + samples / 2u) / samples);
        uint16_t raw = clamp1000(((uint32_t)density * sensitivity + 300u) / 600u);
        state.available = true;
        update_gate_metrics_locked(raw, rising_edges, samples, level);
    }
    xSemaphoreGive(lock);
}

void audio_engine_digital_unavailable(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (state.input_gpio == AUDIO_INPUT_FACTORY_GATE)
        state.available = false;
    xSemaphoreGive(lock);
}
