#include "web_server.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app_mode.h"
#include "controller.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "light_config.h"
#include "ddp_service.h"
#include "effects_engine.h"
#include "audio_engine.h"
#include "wifi.h"

#define WEB_FORM_MAX 2048
#define WEB_STATE_BUFFER 16384
#define WEB_OTA_CHUNK 1024

static const char *TAG = "web";
static httpd_handle_t server_handle;
static volatile bool ota_in_progress;

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

struct json_writer {
    char *buffer;
    size_t capacity;
    size_t length;
    bool ok;
};

static void jw_vprintf(struct json_writer *writer, const char *format,
        va_list args)
{
    if (!writer->ok)
        return;
    int written = vsnprintf(writer->buffer + writer->length,
                            writer->capacity - writer->length, format, args);
    if (written < 0 ||
        (size_t)written >= writer->capacity - writer->length) {
        writer->ok = false;
        return;
    }
    writer->length += (size_t)written;
}

static void jw_printf(struct json_writer *writer, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    jw_vprintf(writer, format, args);
    va_end(args);
}

static void jw_string(struct json_writer *writer, const char *text)
{
    if (!writer->ok)
        return;
    if (writer->length + 1 >= writer->capacity) {
        writer->ok = false;
        return;
    }
    writer->buffer[writer->length++] = '"';
    if (text != NULL) {
        for (const unsigned char *p = (const unsigned char *)text;
                *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') {
                jw_printf(writer, "\\%c", *p);
            } else if (*p < 0x20 || *p == 0x7f) {
                jw_printf(writer, "\\u%04x", (unsigned)*p);
            } else {
                if (writer->length + 1 >= writer->capacity) {
                    writer->ok = false;
                    return;
                }
                writer->buffer[writer->length++] = (char)*p;
            }
        }
    }
    if (writer->length + 1 >= writer->capacity) {
        writer->ok = false;
        return;
    }
    writer->buffer[writer->length++] = '"';
    writer->buffer[writer->length] = '\0';
}

static esp_err_t send_json(httpd_req_t *req, const char *status,
        const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t send_ok(httpd_req_t *req)
{
    return send_json(req, HTTPD_200, "{\"ok\":true}");
}

static esp_err_t send_error(httpd_req_t *req, const char *status,
        const char *message)
{
    struct json_writer writer;
    char buffer[256];
    memset(&writer, 0, sizeof(writer));
    writer.buffer = buffer;
    writer.capacity = sizeof(buffer);
    writer.ok = true;
    writer.buffer[0] = '\0';
    jw_printf(&writer, "{\"ok\":false,\"error\":");
    jw_string(&writer, message != NULL ? message : "unknown error");
    jw_printf(&writer, "}");
    return send_json(req, status, writer.ok ? buffer :
                     "{\"ok\":false,\"error\":\"internal error\"}");
}

static esp_err_t send_result(httpd_req_t *req, esp_err_t err)
{
    if (err == ESP_OK)
        return send_ok(req);
    if (err == ESP_ERR_INVALID_STATE)
        return send_error(req, "503 Service Unavailable",
                          "target is unavailable");
    if (err == ESP_ERR_NOT_SUPPORTED)
        return send_error(req, "503 Service Unavailable",
                          "target does not support this request");
    if (err == ESP_ERR_TIMEOUT)
        return send_error(req, "504 Gateway Timeout", "target timed out");
    if (err == ESP_FAIL)
        return send_error(req, "502 Bad Gateway", "target communication failed");
    return send_error(req, "400 Bad Request", esp_err_to_name(err));
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool form_decode(const char *source, size_t length, char *output,
        size_t capacity)
{
    size_t used = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char value = (unsigned char)source[i];
        if (value == '+') {
            value = ' ';
        } else if (value == '%') {
            if (i + 2 >= length)
                return false;
            int high = hex_value(source[i + 1]);
            int low = hex_value(source[i + 2]);
            if (high < 0 || low < 0)
                return false;
            value = (unsigned char)((high << 4) | low);
            i += 2;
        }
        if (value == 0 || used + 1 >= capacity)
            return false;
        output[used++] = (char)value;
    }
    output[used] = '\0';
    return true;
}

static bool form_get(const char *body, const char *key, char *output,
        size_t capacity)
{
    if (body == NULL || key == NULL || output == NULL || capacity == 0)
        return false;
    size_t key_length = strlen(key);
    const char *position = body;
    while (*position != '\0') {
        const char *end = strchr(position, '&');
        if (end == NULL)
            end = position + strlen(position);
        const char *equals = memchr(position, '=', (size_t)(end - position));
        size_t name_length = equals != NULL ?
            (size_t)(equals - position) : (size_t)(end - position);
        if (name_length == key_length &&
            strncmp(position, key, key_length) == 0) {
            const char *value = equals != NULL ? equals + 1 : end;
            return form_decode(value, (size_t)(end - value), output, capacity);
        }
        position = *end == '\0' ? end : end + 1;
    }
    return false;
}

static bool form_flag(const char *body, const char *key)
{
    char value[16];
    if (!form_get(body, key, value, sizeof(value)))
        return false;
    return strcmp(value, "1") == 0 || strcasecmp(value, "true") == 0 ||
           strcasecmp(value, "on") == 0;
}

static bool parse_uint(const char *text, int base, uint32_t maximum,
        uint32_t *result)
{
    if (text == NULL || text[0] == '\0' || result == NULL)
        return false;
    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(text, &end, base);
    if (errno != 0 || end == text || *end != '\0' || value > maximum)
        return false;
    *result = (uint32_t)value;
    return true;
}

static esp_err_t read_form(httpd_req_t *req, char *buffer, size_t capacity)
{
    if (capacity == 0 || req->content_len + 1 > capacity)
        return ESP_ERR_INVALID_SIZE;
    size_t received = 0;
    while (received < req->content_len) {
        int result = httpd_req_recv(req, buffer + received,
                                    req->content_len - received);
        if (result == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (result <= 0)
            return ESP_FAIL;
        received += (size_t)result;
    }
    buffer[received] = '\0';
    return ESP_OK;
}

static void write_firmware_json(struct json_writer *writer)
{
    const esp_app_desc_t *app = esp_app_get_description();
    jw_printf(writer, "{\"version\":");
    jw_string(writer, app->version);
    jw_printf(writer, ",\"idf\":");
    jw_string(writer, app->idf_ver);
    jw_printf(writer, ",\"build_id\":\"");
    for (size_t i = 0; i < 8; ++i)
        jw_printf(writer, "%02x", (unsigned)app->app_elf_sha256[i]);
    jw_printf(writer, "\"}");
}

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start,
                           index_html_end - index_html_start);
}

static esp_err_t build_state_json(char *buffer, size_t capacity,
        size_t *length)
{
    struct controller_status status;
    struct light_config config;
    struct effects_status effects;
    struct audio_status audio;
    controller_get_status(&status);
    light_config_snapshot(&config);
    effects_status_get(&effects);
    audio_status_get(&audio);

    struct json_writer writer;
    memset(&writer, 0, sizeof(writer));
    writer.buffer = buffer;
    writer.capacity = capacity;
    writer.length = 0;
    writer.ok = true;
    writer.buffer[0] = '\0';

    jw_printf(&writer, "{\"mode\":");
    jw_string(&writer, app_mode_name(app_mode_get()));
    jw_printf(&writer, ",\"next_mode\":");
    jw_string(&writer, app_mode_name(app_mode_get_next()));
    jw_printf(&writer, ",\"firmware\":");
    write_firmware_json(&writer);
    jw_printf(&writer, ",\"target\":{\"transport\":\"uart\",\"online\":%s,\"heartbeat_ms\":%lu,"
              "\"available_mask\":%lu,\"active_mask\":%lu,"
              "\"firmware_major\":%u,\"firmware_minor\":%u,\"channel_count\":%u,"
              "\"frames\":%lu,\"failures\":%lu,\"duty\":[",
              status.online ? "true" : "false",
              (unsigned long)status.heartbeat_ms,
              (unsigned long)status.available_mask,
              (unsigned long)status.active_mask,
              (unsigned)status.firmware_major,
              (unsigned)status.firmware_minor,
              (unsigned)status.channel_count,
              (unsigned long)status.frames,
              (unsigned long)status.failures);
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i)
        jw_printf(&writer, "%s%u", i == 0 ? "" : ",", status.duty[i]);
    jw_printf(&writer, "],\"effect\":{\"active\":%s,\"type\":%u,\"mask\":%lu,"
              "\"level\":%u,\"period_ms\":%u}},\"channels\":[",
              status.effect_active ? "true" : "false",
              (unsigned)status.effect_type,
              (unsigned long)status.effect_mask,
              (unsigned)status.effect_level,
              (unsigned)status.effect_period_ms);
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
        jw_printf(&writer, "%s{\"id\":%u,\"name\":", i == 0 ? "" : ",", i);
        jw_string(&writer, config.names[i]);
        jw_printf(&writer, ",\"available\":%s,\"duty\":%u}",
                  (status.available_mask & (1u << i)) ? "true" : "false",
                  status.duty[i]);
    }
    jw_printf(&writer, "],\"groups\":[");
    for (uint8_t i = 0; i < LIGHT_GROUP_COUNT; ++i) {
        jw_printf(&writer, "%s{\"id\":%u,\"name\":", i == 0 ? "" : ",", i);
        jw_string(&writer, config.groups[i].name);
        jw_printf(&writer, ",\"mask\":%lu}",
                  (unsigned long)config.groups[i].mask);
    }
    jw_printf(&writer, "],\"presets\":[");
    for (uint8_t i = 0; i < LIGHT_PRESET_COUNT; ++i) {
        jw_printf(&writer, "%s{\"id\":%u,\"name\":", i == 0 ? "" : ",", i);
        jw_string(&writer, config.presets[i].name);
        jw_printf(&writer, ",\"duty\":[");
        for (uint8_t c = 0; c < LIGHT_CHANNEL_COUNT; ++c)
            jw_printf(&writer, "%s%u", c == 0 ? "" : ",",
                      config.presets[i].duty[c]);
        jw_printf(&writer, "]}");
    }
    jw_printf(&writer, "],\"effects\":{\"running\":%s,\"frames\":%lu,\"transitions\":%lu,\"mode\":%u,\"effect\":%u,\"brightness\":%u,\"speed\":%u,\"fixture_mask\":%u,\"fire_preset\":%u,\"fuel\":%u,\"cooling\":%u,\"turbulence\":%u,\"wind\":%u,\"spark\":%u,\"flame\":%u,\"movement\":%u,\"temperature\":%u,\"sensitivity\":%u,\"attack\":%u,\"decay\":%u,\"frequency_response\":%u,\"silence_fallback\":%u,\"cycle_seconds\":%u,\"palette\":[%lu,%lu,%lu,%lu,%lu]},\"audio\":{\"enabled\":%s,\"available\":%s,\"calibrated\":%s,\"silence\":%s,\"beat\":%s,\"input_gpio\":%d,\"level\":%u,\"bass\":%u,\"mid\":%u,\"treble\":%u,\"noise_floor\":%u,\"transient\":%u,\"samples\":%lu},\"mqtt\":{\"enabled\":%s,\"host\":",
              effects.running ? "true" : "false", (unsigned long)effects.frames,
              (unsigned long)effects.transitions, effects.settings.mode, effects.settings.effect,
              effects.settings.brightness, effects.settings.speed, effects.settings.fixture_mask,
              effects.settings.fire_preset, effects.settings.fuel, effects.settings.cooling,
              effects.settings.turbulence, effects.settings.wind, effects.settings.spark,
              effects.settings.flame, effects.settings.movement, effects.settings.temperature,
              effects.settings.sensitivity, effects.settings.attack, effects.settings.decay,
              effects.settings.frequency_response, effects.settings.silence_fallback,
              effects.settings.cycle_seconds, (unsigned long)effects.settings.palette[0],
              (unsigned long)effects.settings.palette[1], (unsigned long)effects.settings.palette[2],
              (unsigned long)effects.settings.palette[3], (unsigned long)effects.settings.palette[4],
              audio.enabled ? "true" : "false", audio.available ? "true" : "false",
              audio.calibrated ? "true" : "false", audio.silence ? "true" : "false",
              audio.beat ? "true" : "false", audio.input_gpio, audio.level, audio.bass,
              audio.mid, audio.treble, audio.noise_floor, audio.transient,
              (unsigned long)audio.samples,
              config.mqtt.enabled ? "true" : "false");
    jw_string(&writer, config.mqtt.host);
    jw_printf(&writer, ",\"port\":%u,\"username\":", config.mqtt.port);
    jw_string(&writer, config.mqtt.username);
    jw_printf(&writer, ",\"prefix\":");
    jw_string(&writer, config.mqtt.prefix);
    jw_printf(&writer, ",\"password_set\":%s}}",
              config.mqtt.password[0] != '\0' ? "true" : "false");

    bool connected = false;
    const char *ssid = "";
    int rssi = 0;
    wifi_get_status(&connected, &ssid, &rssi);
    wifi_operating_mode_t wifi_mode = wifi_get_operating_mode();
    char ip[16] = "0.0.0.0";
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(
        wifi_mode == WIFI_OPERATING_MODE_AP ? "WIFI_AP_DEF" : "WIFI_STA_DEF");
    if (netif != NULL) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(netif, &info) == ESP_OK)
            esp_ip4addr_ntoa(&info.ip, ip, sizeof(ip));
    }

    if (writer.ok) {
        writer.length--;
        jw_printf(&writer, ",\"wifi\":{\"mode\":\"%s\",\"connected\":%s,"
                  "\"ssid\":",
                  wifi_mode == WIFI_OPERATING_MODE_AP ? "ap" : "sta",
                  connected ? "true" : "false");
        jw_string(&writer, ssid);
        jw_printf(&writer, ",\"rssi\":%d,\"ip\":", rssi);
        jw_string(&writer, ip);
        jw_printf(&writer, ",\"channel\":%u}}",
                  wifi_mode == WIFI_OPERATING_MODE_AP ?
                  (unsigned)wifi_get_ap_channel() : 0u);
    }

    if (!writer.ok)
        return ESP_ERR_NO_MEM;
    *length = writer.length;
    return ESP_OK;
}

static esp_err_t state_get(httpd_req_t *req)
{
    char *buffer = malloc(WEB_STATE_BUFFER);
    if (buffer == NULL)
        return send_error(req, HTTPD_500, "out of memory");
    size_t length = 0;
    esp_err_t err = build_state_json(buffer, WEB_STATE_BUFFER, &length);
    if (err != ESP_OK) {
        free(buffer);
        return send_error(req, HTTPD_500, "state response too large");
    }
    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t result = httpd_resp_send(req, buffer, (ssize_t)length);
    free(buffer);
    return result;
}

static esp_err_t channel_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char channel_text[16], duty_text[16];
    uint32_t channel, duty;
    if (!form_get(body, "channel", channel_text, sizeof(channel_text)) ||
        !form_get(body, "duty", duty_text, sizeof(duty_text)) ||
        !parse_uint(channel_text, 10, LIGHT_CHANNEL_COUNT - 1, &channel) ||
        !parse_uint(duty_text, 10, 1000, &duty))
        return send_error(req, HTTPD_400, "invalid channel or duty");
    return send_result(req, controller_set_channel((uint8_t)channel,
                                                   (uint16_t)duty));
}

static esp_err_t channel_name_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char channel_text[16], name[LIGHT_NAME_MAX];
    uint32_t channel;
    if (!form_get(body, "channel", channel_text, sizeof(channel_text)) ||
        !parse_uint(channel_text, 10, LIGHT_CHANNEL_COUNT - 1, &channel) ||
        !form_get(body, "name", name, sizeof(name)))
        return send_error(req, HTTPD_400, "invalid channel or name");
    return send_result(req, light_config_set_name((uint8_t)channel, name));
}

static esp_err_t all_off_post(httpd_req_t *req)
{
    return send_result(req, ddp_all_off());
}

static esp_err_t group_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char index_text[16], duty_text[16];
    uint32_t index, duty;
    if (!form_get(body, "index", index_text, sizeof(index_text)) ||
        !form_get(body, "duty", duty_text, sizeof(duty_text)) ||
        !parse_uint(index_text, 10, LIGHT_GROUP_COUNT - 1, &index) ||
        !parse_uint(duty_text, 10, 1000, &duty))
        return send_error(req, HTTPD_400, "invalid group or duty");
    return send_result(req, controller_set_group((uint8_t)index,
                                                 (uint16_t)duty));
}

static esp_err_t group_config_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char index_text[16];
    uint32_t index;
    if (!form_get(body, "index", index_text, sizeof(index_text)) ||
        !parse_uint(index_text, 10, LIGHT_GROUP_COUNT - 1, &index))
        return send_error(req, HTTPD_400, "invalid group");
    if (form_flag(body, "clear"))
        return send_result(req, light_config_clear_group((uint8_t)index));

    char name[LIGHT_GROUP_NAME_MAX], mask_text[32];
    uint32_t mask;
    if (!form_get(body, "name", name, sizeof(name)) ||
        !form_get(body, "mask", mask_text, sizeof(mask_text)) ||
        !parse_uint(mask_text, 0, (1u << LIGHT_CHANNEL_COUNT) - 1u, &mask) ||
        mask == 0)
        return send_error(req, HTTPD_400, "invalid group name or mask");
    return send_result(req,
        light_config_set_group((uint8_t)index, name, mask));
}

static bool parse_effect_type(const char *text, uint8_t *type)
{
    if (strcasecmp(text, "off") == 0)
        *type = LIGHT_EFFECT_OFF;
    else if (strcasecmp(text, "solid") == 0)
        *type = LIGHT_EFFECT_SOLID;
    else if (strcasecmp(text, "breathe") == 0)
        *type = LIGHT_EFFECT_BREATHE;
    else if (strcasecmp(text, "strobe") == 0)
        *type = LIGHT_EFFECT_STROBE;
    else if (strcasecmp(text, "chase") == 0)
        *type = LIGHT_EFFECT_CHASE;
    else if (strcasecmp(text, "alternate") == 0)
        *type = LIGHT_EFFECT_ALTERNATE;
    else {
        uint32_t numeric;
        if (!parse_uint(text, 10, LIGHT_EFFECT_ALTERNATE, &numeric))
            return false;
        *type = (uint8_t)numeric;
    }
    return true;
}

static esp_err_t effect_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char type_text[16];
    if (!form_get(body, "type", type_text, sizeof(type_text)))
        return send_error(req, HTTPD_400, "missing effect type");
    uint8_t type;
    if (!parse_effect_type(type_text, &type))
        return send_error(req, HTTPD_400, "invalid effect type");

    uint32_t mask = 0, level = 1000, period = 1000;
    char value[32];
    bool have_mask = form_get(body, "mask", value, sizeof(value));
    if (have_mask && !parse_uint(value, 0, (1u << LIGHT_CHANNEL_COUNT) - 1u,
                                 &mask))
        return send_error(req, HTTPD_400, "invalid effect mask");
    if (form_get(body, "level", value, sizeof(value)) &&
        !parse_uint(value, 10, 1000, &level))
        return send_error(req, HTTPD_400, "invalid effect level");
    if (form_get(body, "period", value, sizeof(value)) &&
        !parse_uint(value, 10, 60000, &period))
        return send_error(req, HTTPD_400, "invalid effect period");
    if (type != LIGHT_EFFECT_OFF && !have_mask) {
        struct controller_status status;
        controller_get_status(&status);
        mask = status.available_mask;
    }
    if (type != LIGHT_EFFECT_OFF && mask == 0)
        return send_error(req, HTTPD_400, "effect mask is empty");
    return send_result(req, controller_set_effect(type, mask,
            (uint16_t)level, (uint16_t)period));
}

/* Omitted values retain their persisted setting, allowing a compact HTTP/MQTT
 * control surface as well as the embedded Effects panel. */
static bool effects_number(const char *body, const char *key, uint16_t *field,
                           uint32_t maximum)
{
    char value[24]; uint32_t n;
    if (!form_get(body, key, value, sizeof(value))) return true;
    if (!parse_uint(value, 10, maximum, &n)) return false;
    *field=(uint16_t)n; return true;
}

static esp_err_t effects_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX], action[20];
    if (read_form(req,body,sizeof(body)) != ESP_OK) return send_error(req,HTTPD_400,"invalid effects form");
    if (!form_get(body,"action",action,sizeof(action))) snprintf(action,sizeof(action),"save");
    if (!strcmp(action,"random")) return send_result(req,effects_random());
    if (!strcmp(action,"off")) return send_result(req,effects_activate(EFFECT_OFF,EFFECTS_MODE_OFF));
    struct effects_settings s; effects_settings_get(&s);
    uint32_t n; char value[40];
    if (form_get(body,"effect",value,sizeof(value))) { if(!parse_uint(value,10,EFFECT_COUNT-1,&n)) return send_error(req,HTTPD_400,"invalid effect"); s.effect=n; }
    if (form_get(body,"mode",value,sizeof(value))) { if(!parse_uint(value,10,EFFECTS_MODE_OFF,&n)) return send_error(req,HTTPD_400,"invalid mode"); s.mode=n; }
    if (form_get(body,"fixture_mask",value,sizeof(value))) { if(!parse_uint(value,0,0xffff,&n)||!n) return send_error(req,HTTPD_400,"invalid fixture mask"); s.fixture_mask=n; }
    if (!effects_number(body,"brightness",&s.brightness,1000) || !effects_number(body,"speed",&s.speed,1000) ||
        !effects_number(body,"fuel",&s.fuel,1000) || !effects_number(body,"cooling",&s.cooling,1000) ||
        !effects_number(body,"turbulence",&s.turbulence,1000) || !effects_number(body,"wind",&s.wind,1000) ||
        !effects_number(body,"spark",&s.spark,1000) || !effects_number(body,"flame",&s.flame,1000) ||
        !effects_number(body,"movement",&s.movement,1000) || !effects_number(body,"temperature",&s.temperature,1000) ||
        !effects_number(body,"sensitivity",&s.sensitivity,1000) || !effects_number(body,"attack",&s.attack,1000) ||
        !effects_number(body,"decay",&s.decay,1000) || !effects_number(body,"frequency_response",&s.frequency_response,1000) ||
        !effects_number(body,"silence_fallback",&s.silence_fallback,1) || !effects_number(body,"cycle_seconds",&s.cycle_seconds,3600))
        return send_error(req,HTTPD_400,"invalid effects value");
    if (form_get(body,"fire_preset",value,sizeof(value))) { if(!parse_uint(value,10,FIRE_HELLFIRE,&n)) return send_error(req,HTTPD_400,"invalid fire preset"); s.fire_preset=n; }
    if (form_get(body,"palette",value,sizeof(value))) {
        char *save=NULL; unsigned i=0;
        for (char *token=strtok_r(value,",",&save); token && i<5; token=strtok_r(NULL,",",&save),i++) {
            char *end=NULL; unsigned long rgb=strtoul(token,&end,16);
            if(end==token || *end || rgb>0xffffff) return send_error(req,HTTPD_400,"invalid palette");
            s.palette[i]=(uint32_t)rgb;
        }
        if(i != 5) return send_error(req,HTTPD_400,"palette needs five colors");
    }
    s.enabled = s.mode == EFFECTS_MODE_AUTONOMOUS || s.mode == EFFECTS_MODE_AUDIO;
    esp_err_t err=effects_settings_save(&s);
    if (err == ESP_OK && (!strcmp(action,"activate") || s.enabled)) err=effects_activate(s.effect,s.mode);
    return send_result(req,err);
}

static esp_err_t audio_post(httpd_req_t *req)
{
    char body[256], value[24]; uint32_t enabled=0,sens,attack,decay; int gpio=-1;
    struct effects_settings s; effects_settings_get(&s); sens=s.sensitivity; attack=s.attack; decay=s.decay;
    if(read_form(req,body,sizeof(body))!=ESP_OK) return send_error(req,HTTPD_400,"invalid audio form");
    if(form_get(body,"enabled",value,sizeof(value)) && !parse_uint(value,10,1,&enabled)) return send_error(req,HTTPD_400,"invalid enabled");
    if(form_get(body,"gpio",value,sizeof(value))) { char *end=NULL; long v=strtol(value,&end,10); if(end==value||*end||v < AUDIO_INPUT_FACTORY_GATE||v>21) return send_error(req,HTTPD_400,"invalid audio input"); gpio=v; }
    if(form_get(body,"sensitivity",value,sizeof(value))&&!parse_uint(value,10,1000,&sens)) return send_error(req,HTTPD_400,"invalid sensitivity");
    if(form_get(body,"attack",value,sizeof(value))&&!parse_uint(value,10,1000,&attack)) return send_error(req,HTTPD_400,"invalid attack");
    if(form_get(body,"decay",value,sizeof(value))&&!parse_uint(value,10,1000,&decay)) return send_error(req,HTTPD_400,"invalid decay");
    s.sensitivity=sens; s.attack=attack; s.decay=decay; (void)effects_settings_save(&s);
    return send_result(req,audio_engine_configure(enabled,gpio,sens,attack,decay));
}

static bool parse_preset_duties(const char *text, uint16_t *duty)
{
    const char *position = text;
    for (uint8_t i = 0; i < LIGHT_CHANNEL_COUNT; ++i) {
        const char *comma = strchr(position, ',');
        if (comma == NULL && i + 1 != LIGHT_CHANNEL_COUNT &&
            i + 1 != PROTOCOL_LEGACY_CHANNEL_COUNT)
            return false;
        const char *end = comma != NULL ? comma : position + strlen(position);
        if (end == position || (size_t)(end - position) >= 12)
            return false;
        char number[12];
        memcpy(number, position, (size_t)(end - position));
        number[end - position] = '\0';
        uint32_t value;
        if (!parse_uint(number, 10, 1000, &value))
            return false;
        duty[i] = (uint16_t)value;
        if (comma == NULL) {
            for (++i; i < LIGHT_CHANNEL_COUNT; ++i)
                duty[i] = 0;
            return true;
        }
        position = comma + 1;
    }
    return false;
}

static esp_err_t preset_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char index_text[16];
    uint32_t index;
    if (!form_get(body, "index", index_text, sizeof(index_text)) ||
        !parse_uint(index_text, 10, LIGHT_PRESET_COUNT - 1, &index))
        return send_error(req, HTTPD_400, "invalid preset");
    if (form_flag(body, "clear"))
        return send_result(req, light_config_clear_preset((uint8_t)index));

    char name[LIGHT_PRESET_NAME_MAX], duties[256];
    uint16_t values[LIGHT_CHANNEL_COUNT];
    if (!form_get(body, "name", name, sizeof(name)) ||
        !form_get(body, "duties", duties, sizeof(duties)) ||
        !parse_preset_duties(duties, values))
        return send_error(req, HTTPD_400, "invalid preset name or duties");
    return send_result(req,
        light_config_set_preset((uint8_t)index, name, values));
}

static esp_err_t preset_apply_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char index_text[16];
    uint32_t index;
    if (!form_get(body, "index", index_text, sizeof(index_text)) ||
        !parse_uint(index_text, 10, LIGHT_PRESET_COUNT - 1, &index))
        return send_error(req, HTTPD_400, "invalid preset");
    struct light_config config;
    light_config_snapshot(&config);
    if (config.presets[index].name[0] == '\0')
        return send_error(req, HTTPD_404, "preset is empty");
    return send_result(req, controller_apply_duties(config.presets[index].duty));
}

static esp_err_t mqtt_settings_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char host[LIGHT_MQTT_HOST_MAX], username[LIGHT_MQTT_USER_MAX];
    char password[LIGHT_MQTT_PASS_MAX], prefix[LIGHT_MQTT_PREFIX_MAX];
    char port_text[16];
    if (!form_get(body, "host", host, sizeof(host)) ||
        !form_get(body, "prefix", prefix, sizeof(prefix)))
        return send_error(req, HTTPD_400, "missing MQTT settings");
    if (!form_get(body, "username", username, sizeof(username)))
        username[0] = '\0';
    uint32_t port = 1883;
    if (form_get(body, "port", port_text, sizeof(port_text)) &&
        port_text[0] != '\0' &&
        !parse_uint(port_text, 10, 65535, &port))
        return send_error(req, HTTPD_400, "invalid MQTT port");

    const char *password_value = NULL;
    if (form_flag(body, "clear_password")) {
        password_value = "";
    } else if (form_get(body, "password", password, sizeof(password)) &&
               password[0] != '\0') {
        password_value = password;
    }
    bool enabled = form_flag(body, "enabled");
    return send_result(req, light_config_set_mqtt(host, (uint16_t)port,
            username, password_value, prefix, enabled));
}

static wifi_auth_mode_t parse_wifi_auth(const char *text)
{
    if (text == NULL)
        return WIFI_AUTH_WPA2_PSK;
    if (strcasecmp(text, "open") == 0)
        return WIFI_AUTH_OPEN;
    if (strcasecmp(text, "wep") == 0)
        return WIFI_AUTH_WEP;
    if (strcasecmp(text, "wpa") == 0)
        return WIFI_AUTH_WPA_PSK;
    if (strcasecmp(text, "wpa3") == 0)
        return WIFI_AUTH_WPA3_PSK;
    return WIFI_AUTH_WPA2_PSK;
}

static esp_err_t wifi_settings_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char ssid[33], password[65], auth[16];
    if (!form_get(body, "ssid", ssid, sizeof(ssid)))
        return send_error(req, HTTPD_400, "missing WiFi SSID");
    if (!form_get(body, "password", password, sizeof(password)))
        password[0] = '\0';
    if (!form_get(body, "auth", auth, sizeof(auth)))
        snprintf(auth, sizeof(auth), "wpa2");
    esp_err_t err;
    if (ssid[0] == '\0') {
        err = wifi_clear_config();
    } else if (strlen(ssid) > 31 || strlen(password) > 63) {
        return send_error(req, HTTPD_400, "WiFi credentials too long");
    } else {
        err = wifi_save_config(ssid, password, parse_wifi_auth(auth));
    }
    if (err == ESP_OK)
        return send_json(req, HTTPD_200,
                         "{\"ok\":true,\"reboot_required\":true}");
    return send_result(req, err);
}

static void reboot_timer_callback(void *argument)
{
    (void)argument;
    esp_restart();
}

static void schedule_reboot(uint32_t delay_ms)
{
    esp_timer_create_args_t args = {
        .callback = reboot_timer_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "web_reboot",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t timer;
    if (esp_timer_create(&args, &timer) != ESP_OK)
        return;
    if (esp_timer_start_once(timer, (uint64_t)delay_ms * 1000u) != ESP_OK)
        esp_timer_delete(timer);
}

static esp_err_t mode_post(httpd_req_t *req)
{
    char body[WEB_FORM_MAX];
    if (read_form(req, body, sizeof(body)) != ESP_OK)
        return send_error(req, HTTPD_400, "invalid form body");
    char mode_text[16];
    if (!form_get(body, "mode", mode_text, sizeof(mode_text)))
        return send_error(req, HTTPD_400, "missing mode");
    enum app_mode mode;
    if (!app_mode_parse(mode_text, &mode))
        return send_error(req, HTTPD_400, "invalid mode");
    esp_err_t err = app_mode_set(mode);
    if (err != ESP_OK)
        return send_result(req, err);
    bool reboot = form_flag(body, "reboot");
    const char *target_swd = "null";
    if (reboot && app_mode_get() == APP_MODE_CONTROLLER &&
        mode == APP_MODE_PROGRAMMER)
        target_swd = controller_return_swd() ? "true" : "false";
    char response[160];
    snprintf(response, sizeof(response),
             "{\"ok\":true,\"mode\":\"saved\",\"target_swd\":%s,"
             "\"rebooting\":%s%s}",
             target_swd, reboot ? "true" : "false",
             reboot ? "" : ",\"reboot_required\":true");
    esp_err_t send_err = send_json(req, HTTPD_200, response);
    if (reboot)
        schedule_reboot(300);
    return send_err;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    const char *body = "{\"ok\":true,\"rebooting\":true}";
    if (app_mode_get() == APP_MODE_CONTROLLER &&
        app_mode_get_next() == APP_MODE_PROGRAMMER &&
        !controller_return_swd())
        body = "{\"ok\":true,\"rebooting\":true,\"target_swd\":false}";
    esp_err_t err = send_json(req, HTTPD_200, body);
    schedule_reboot(250);
    return err;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    if (ota_in_progress)
        return send_error(req, "409 Conflict", "OTA already in progress");
    if (req->content_len == 0)
        return send_error(req, HTTPD_400, "empty firmware body");
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    if (partition == NULL)
        return send_error(req, HTTPD_400, "no OTA partition available");
    if (req->content_len > partition->size)
        return send_error(req, HTTPD_400, "firmware does not fit OTA slot");

    ota_in_progress = true;
    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(partition, req->content_len, &handle);
    if (err != ESP_OK) {
        ota_in_progress = false;
        return send_result(req, err);
    }

    uint8_t *chunk = malloc(WEB_OTA_CHUNK);
    if (chunk == NULL) {
        esp_ota_abort(handle);
        ota_in_progress = false;
        return send_error(req, HTTPD_500, "out of memory");
    }

    size_t remaining = req->content_len;
    bool success = true;
    while (remaining > 0) {
        size_t wanted = remaining < WEB_OTA_CHUNK ? remaining : WEB_OTA_CHUNK;
        int received = httpd_req_recv(req, (char *)chunk, wanted);
        if (received == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (received <= 0) {
            success = false;
            break;
        }
        err = esp_ota_write(handle, chunk, (size_t)received);
        if (err != ESP_OK) {
            success = false;
            break;
        }
        remaining -= (size_t)received;
    }
    free(chunk);

    if (success)
        err = esp_ota_end(handle);
    else {
        esp_ota_abort(handle);
        err = ESP_FAIL;
    }
    if (err == ESP_OK)
        err = esp_ota_set_boot_partition(partition);
    ota_in_progress = false;

    if (err != ESP_OK)
        return send_result(req, err);
    return send_json(req, HTTPD_200,
        "{\"ok\":true,\"reboot_required\":true,\"next_boot\":\"ota\"}");
}

#define DDP_BODY_MAX 10240
#define DDP_SETTINGS(F) F(enabled) F(port) F(pixels) F(fps) F(timeout) F(fallback) F(manual_override) F(destination)
#define DDP_MAP_FIELDS(F) F(enabled) F(kind) F(pixel) F(brightness) F(gamma) F(white) F(amber) F(source) F(invert)
#define DDP_MOTOR_FIELDS(F) F(output) F(mode) F(pixel) F(fixed) F(minimum) F(maximum) F(smoothing) F(accel) F(decel) F(boost) F(boost_ms) F(stop_ms)

static void ddp_json_numbers(struct json_writer *w, const uint16_t *values, size_t count)
{
    jw_printf(w, "[");
    for (size_t i = 0; i < count; i++)
        jw_printf(w, "%s%u", i ? "," : "", values[i]);
    jw_printf(w, "]");
}

static esp_err_t ddp_get(httpd_req_t *req)
{
    struct ddp_config *c = malloc(sizeof(*c));
    struct ddp_status *s = malloc(sizeof(*s));
    char *body = malloc(WEB_STATE_BUFFER);
    if (!c || !s || !body) {
        free(c); free(s); free(body);
        return send_error(req, HTTPD_500, "out of memory");
    }
    ddp_config_get(c);
    ddp_status_get(s);
    uint32_t owned, overridden;
    bool emergency;
    controller_ownership(&owned, &overridden, &emergency);
    struct json_writer w = {.buffer = body, .capacity = WEB_STATE_BUFFER, .ok = true};
    jw_printf(&w, "{\"config\":{\"version\":%lu", (unsigned long)c->version);
#define FIELD(name) jw_printf(&w, ",\"" #name "\":%u", c->name);
    DDP_SETTINGS(FIELD)
#undef FIELD
    jw_printf(&w, ",\"maps\":[");
    for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
        const struct ddp_mapping *m = &c->maps[i];
        jw_printf(&w, "%s{\"name\":", i ? "," : "");
        jw_string(&w, m->name);
#define FIELD(name) m->name,
        const uint16_t fields[] = {DDP_MAP_FIELDS(FIELD)};
#undef FIELD
        jw_printf(&w, ",\"values\":");
        ddp_json_numbers(&w, fields, sizeof(fields) / sizeof(*fields));
        jw_printf(&w, ",\"output\":");
        ddp_json_numbers(&w, m->output, DDP_COMPONENTS);
        jw_printf(&w, ",\"limit\":");
        ddp_json_numbers(&w, m->limit, DDP_COMPONENTS);
        jw_printf(&w, ",\"gain\":");
        ddp_json_numbers(&w, m->gain, DDP_COMPONENTS);
        jw_printf(&w, "}");
    }
    jw_printf(&w, "],\"motors\":[");
    for (unsigned i = 0; i < DDP_MOTORS; i++) {
        const struct ddp_motor *m = &c->motors[i];
#define FIELD(name) m->name,
        const uint16_t fields[] = {DDP_MOTOR_FIELDS(FIELD)};
#undef FIELD
        jw_printf(&w, "%s", i ? "," : "");
        ddp_json_numbers(&w, fields, sizeof(fields) / sizeof(*fields));
    }
    jw_printf(&w, "]},\"status\":{\"active\":%s,\"listening\":%s,\"released\":%s,\"emergency\":%s,"
              "\"packets\":%lu,\"errors\":%lu,\"pushes\":%lu,\"applied\":%lu,\"coalesced\":%lu,"
              "\"incoming_fps\":%lu,\"applied_fps\":%lu,\"age_ms\":%ld,\"owned\":%lu,\"overridden\":%lu,"
              "\"preview\":\"",
              s->active ? "true" : "false", s->listening ? "true" : "false",
              s->released ? "true" : "false", emergency ? "true" : "false",
              (unsigned long)s->packets, (unsigned long)s->errors,
              (unsigned long)s->pushes, (unsigned long)s->applied, (unsigned long)s->coalesced,
              (unsigned long)s->incoming_fps, (unsigned long)s->applied_fps,
              (long)s->age_ms, (unsigned long)owned, (unsigned long)overridden);
    for (unsigned i = 0; i < 3u * c->pixels; i++)
        jw_printf(&w, "%02x", s->preview[i]);
    jw_printf(&w, "\"},\"light_mask\":%u,\"motor_mask\":%u,\"laser_mask\":%u,\"fan\":%u}",
              DDP_LIGHT_MASK, DDP_MOTOR_MASK, DDP_LASER_MASK, DDP_FAN_ID);
    esp_err_t err = w.ok ? send_json(req, HTTPD_200, body)
                         : send_error(req, HTTPD_500, "DDP response too large");
    free(c); free(s); free(body);
    return err;
}

static bool ddp_number(const char *body, const char *key, uint32_t max, uint32_t *value)
{
    char text[16];
    return form_get(body, key, text, sizeof(text)) && parse_uint(text, 10, max, value);
}

static bool ddp_array(const char *body, const char *key, uint16_t *out, size_t count)
{
    char text[192];
    if (!form_get(body, key, text, sizeof(text)))
        return false;
    const char *position = text;
    for (size_t i = 0; i < count; i++) {
        if (*position < '0' || *position > '9')
            return false;
        char *end;
        unsigned long n = strtoul(position, &end, 10);
        if (n > UINT16_MAX || *end != (i + 1 == count ? '\0' : ','))
            return false;
        out[i] = n;
        position = end + 1;
    }
    return true;
}

static bool ddp_read_config(const char *body, struct ddp_config *c)
{
    uint32_t n;
    if (!ddp_number(body, "version", DDP_CONFIG_VERSION, &n) ||
        (n != 1 && n != DDP_CONFIG_VERSION))
        return false;
    c->version = n;
#define FIELD(f) if (!ddp_number(body, #f, UINT16_MAX, &n)) return false; c->f = n;
    DDP_SETTINGS(FIELD)
#undef FIELD
    for (unsigned i = 0; i < DDP_MAX_MAPS; i++) {
        struct ddp_mapping *m = &c->maps[i];
        char key[20];
        snprintf(key, sizeof(key), "name%u", i);
        if (!form_get(body, key, m->name, sizeof(m->name)))
            return false;
        uint16_t fields[9 + DDP_COMPONENTS * 3];
        snprintf(key, sizeof(key), "map%u", i);
        if (!ddp_array(body, key, fields, sizeof(fields) / sizeof(*fields)))
            return false;
        unsigned pos = 0;
#define FIELD(f) m->f = fields[pos++];
        DDP_MAP_FIELDS(FIELD)
#undef FIELD
        memcpy(m->output, fields + pos, sizeof(m->output));
        memcpy(m->limit, fields + pos + DDP_COMPONENTS, sizeof(m->limit));
        memcpy(m->gain, fields + pos + DDP_COMPONENTS * 2, sizeof(m->gain));
    }
    for (unsigned i = 0; i < DDP_MOTORS; i++) {
        char key[16];
        uint16_t fields[12];
        snprintf(key, sizeof(key), "motor%u", i);
        if (!ddp_array(body, key, fields, sizeof(fields) / sizeof(*fields)))
            return false;
        unsigned pos = 0;
#define FIELD(f) c->motors[i].f = fields[pos++];
        DDP_MOTOR_FIELDS(FIELD)
#undef FIELD
    }
    return true;
}
#undef DDP_SETTINGS
#undef DDP_MAP_FIELDS
#undef DDP_MOTOR_FIELDS

static esp_err_t ddp_post(httpd_req_t *req)
{
    if (req->content_len >= DDP_BODY_MAX)
        return send_error(req, HTTPD_400, "DDP configuration too large");
    char *body = malloc(req->content_len + 1);
    struct ddp_config *c = calloc(1, sizeof(*c));
    if (!body || !c) {
        free(body); free(c);
        return send_error(req, HTTPD_500, "out of memory");
    }
    esp_err_t err = read_form(req, body, req->content_len + 1);
    if (err == ESP_OK)
        err = ddp_read_config(body, c) ? ddp_config_save(c) : ESP_ERR_INVALID_ARG;
    free(body); free(c);
    return send_result(req, err);
}

static esp_err_t ddp_action(httpd_req_t *req)
{
    char body[160], action[24];
    if (read_form(req, body, sizeof(body)) != ESP_OK ||
        !form_get(body, "action", action, sizeof(action)))
        return send_error(req, HTTPD_400, "Missing DDP action");
    if (!strcmp(action, "release") || !strcmp(action, "resume")) {
        ddp_release(!strcmp(action, "release"));
        return send_ok(req);
    }
    if (!strcmp(action, "emergency") || !strcmp(action, "clear_emergency"))
        return send_result(req, ddp_emergency(!strcmp(action, "emergency")));
    if (!strcmp(action, "test")) {
        uint32_t pixel;
        uint16_t channels[3];
        if (ddp_number(body, "pixel", DDP_MAX_PIXELS - 1, &pixel) &&
            ddp_array(body, "rgb", channels, 3) &&
            channels[0] <= 255 && channels[1] <= 255 && channels[2] <= 255) {
            uint8_t rgb[] = {channels[0], channels[1], channels[2]};
            return send_result(req, ddp_test_pixel(pixel, rgb));
        }
    }
    return send_error(req, HTTPD_400, "Invalid DDP action or test color");
}

static esp_err_t laser_action(httpd_req_t *req)
{
    char body[160], action[16];
    if (read_form(req, body, sizeof(body)) != ESP_OK ||
        !form_get(body, "action", action, sizeof(action)))
        return send_error(req, HTTPD_400, "Missing laser action");
    if (!strcmp(action, "arm"))
        return send_result(req, controller_laser_arm());
    uint32_t channel, duty, ms;
    if (!strcmp(action, "pulse") &&
        ddp_number(body, "channel", LIGHT_CHANNEL_COUNT - 1, &channel) &&
        ddp_number(body, "duty", 1000, &duty) &&
        ddp_number(body, "ms", 1000, &ms))
        return send_result(req, controller_laser_pulse(channel, duty, ms));
    return send_error(req, HTTPD_400, "Invalid laser action");
}

static const httpd_uri_t routes[] = {
    { .uri = "/", .method = HTTP_GET, .handler = root_get },
    { .uri = "/api/state", .method = HTTP_GET, .handler = state_get },
    { .uri = "/api/channel", .method = HTTP_POST, .handler = channel_post },
    { .uri = "/api/channel/name", .method = HTTP_POST,
      .handler = channel_name_post },
    { .uri = "/api/all_off", .method = HTTP_POST, .handler = all_off_post },
    { .uri = "/api/group", .method = HTTP_POST, .handler = group_post },
    { .uri = "/api/group/config", .method = HTTP_POST,
      .handler = group_config_post },
    { .uri = "/api/effect", .method = HTTP_POST, .handler = effect_post },
    { .uri = "/api/effects", .method = HTTP_POST, .handler = effects_post },
    { .uri = "/api/audio", .method = HTTP_POST, .handler = audio_post },
    { .uri = "/api/preset", .method = HTTP_POST, .handler = preset_post },
    { .uri = "/api/preset/apply", .method = HTTP_POST,
      .handler = preset_apply_post },
    { .uri = "/api/settings/mqtt", .method = HTTP_POST,
      .handler = mqtt_settings_post },
    { .uri = "/api/wifi", .method = HTTP_POST,
      .handler = wifi_settings_post },
    { .uri = "/api/mode", .method = HTTP_POST, .handler = mode_post },
    { .uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_post },
    { .uri = "/api/ota", .method = HTTP_POST, .handler = ota_post },
    { .uri = "/api/ddp", .method = HTTP_GET, .handler = ddp_get },
    { .uri = "/api/ddp", .method = HTTP_POST, .handler = ddp_post },
    { .uri = "/api/ddp/action", .method = HTTP_POST, .handler = ddp_action },
    { .uri = "/api/laser", .method = HTTP_POST, .handler = laser_action },
};

static esp_err_t programmer_state(httpd_req_t *req)
{
    char buffer[512] = "";
    struct json_writer writer = {
        .buffer = buffer, .capacity = sizeof(buffer), .ok = true,
    };
    jw_printf(&writer, "{\"mode\":\"programmer\",\"next_mode\":");
    jw_string(&writer, app_mode_name(app_mode_get_next()));
    jw_printf(&writer, ",\"firmware\":");
    write_firmware_json(&writer);
    jw_printf(&writer, ",\"target\":{\"transport\":\"swd\",\"online\":null}}");
    if (!writer.ok)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Unable to encode state");
    return send_json(req, HTTPD_200, buffer);
}

static esp_err_t programmer_root(httpd_req_t *req)
{
    static const char html[] =
        "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
        "<title>SPOOBOOLA Programmer</title>"
        "<style>body{font:17px system-ui;max-width:40rem;margin:3rem auto;padding:0 1rem}"
        "button{font:inherit;padding:0.5rem}</style>"
        "<h1>SPOOBOOLA Programmer</h1><p id=firmware></p>"
        "<p>Use a CMSIS-DAP client on TCP port 4441 to check the SWD target.</p>"
        "<p>Prepare the target for UART before switching modes.</p>"
        "<p><button id=restore>Return to controller and reboot</button> "
        "<button id=reboot>Reboot device</button></p>"
        "<h2>Firmware OTA</h2><label>ESP32-C3 application image "
        "<input id=image type=file accept='.bin,application/octet-stream'></label> "
        "<button id=upload>Upload firmware</button><p id=status role=status></p>"
        "<script>const el=id=>document.getElementById(id);"
        "const buttons=document.querySelectorAll('button');"
        "async function post(path,body,type,message){"
        "buttons.forEach(button=>button.disabled=true);"
        "el('status').textContent='Working…';"
        "try{const res=await fetch(path,{method:'POST',body,headers:{'Content-Type':type}});"
        "if(!res.ok)throw Error(await res.text());el('status').textContent=message;"
        "}catch(e){el('status').textContent=e.message;}"
        "finally{buttons.forEach(button=>button.disabled=false);}}"
        "const form='application/x-www-form-urlencoded';"
        "el('restore').onclick=()=>post('/api/mode','mode=controller&reboot=1',form,'Rebooting into controller mode.');"
        "el('reboot').onclick=()=>post('/api/reboot','',form,'Rebooting.');"
        "el('upload').onclick=()=>{const file=el('image').files[0];"
        "if(file)post('/api/ota',file,'application/octet-stream','Firmware uploaded. Reboot to apply.');"
        "else el('status').textContent='Select a firmware image.';};"
        "fetch('/api/state').then(res=>res.json()).then(s=>{el('firmware').textContent="
        "'Firmware '+s.firmware.version+' ('+s.firmware.build_id+') · Next boot: '+s.next_mode;})"
        ".catch(()=>{el('firmware').textContent='Firmware status unavailable.';});</script>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, html);
}

static const httpd_uri_t programmer_routes[] = {
    { .uri = "/", .method = HTTP_GET, .handler = programmer_root },
    { .uri = "/api/state", .method = HTTP_GET, .handler = programmer_state },
    { .uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_post },
    { .uri = "/api/ota", .method = HTTP_POST, .handler = ota_post },
    { .uri = "/api/mode", .method = HTTP_POST, .handler = mode_post },
};

static esp_err_t start_web(const httpd_uri_t *handlers, size_t count)
{
    if (server_handle != NULL)
        return ESP_OK;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = count;
    config.stack_size = 8192;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;
    esp_err_t err = httpd_start(&server_handle, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        server_handle = NULL;
        return err;
    }
    for (size_t i = 0; i < count; ++i) {
        err = httpd_register_uri_handler(server_handle, &handlers[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s failed: %s", handlers[i].uri,
                     esp_err_to_name(err));
            httpd_stop(server_handle);
            server_handle = NULL;
            return err;
        }
    }
    ESP_LOGI(TAG, "web server listening on port 80");
    return ESP_OK;
}

esp_err_t web_server_start(void)
{
    return start_web(routes, sizeof(routes) / sizeof(routes[0]));
}

esp_err_t web_server_start_programmer(void)
{
    return start_web(programmer_routes, sizeof(programmer_routes) / sizeof(programmer_routes[0]));
}
