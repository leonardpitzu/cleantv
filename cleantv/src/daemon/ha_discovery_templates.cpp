#include "daemon/ha_discovery.hpp"

namespace cleantv {
namespace daemon {
namespace {

// Each entity's own discovery config, under the category mqtt.entities can switch off
// (controls, oled, video, system, diagnostics). complete() adds what every entity shares after these
// keys, in the order Home Assistant has them retained.
const char *const kEntities = R"GHJSON([
  {"type": "sensor", "id": "system_health", "cat": "system", "conf": {
    "name": "System Health",
    "state_topic": "tv/telemetry",
    "value_template": "{{ (value_json.get('system_health') or {}).get('state') if value_json.get('system_health') else none }}",
    "device_class": "enum",
    "options": ["ok", "warning"],
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ ((value_json.get('system_health') or {}).get('attributes') or {}) | tojson }}",
    "icon": "mdi:chip"}},
  {"type": "sensor", "id": "play_state", "cat": "controls", "conf": {
    "name": "Player State",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"Off\" if value_json.get('tvOff') else ((value_json.get('media') or {}).get('state') if value_json.get('media') else None) }}",
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ ((value_json.get('play_state') or {}).get('attributes') or {}) | tojson }}",
    "icon": "mdi:play-pause",
    "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}"}},
  {"type": "number", "id": "oled_light", "cat": "video", "conf": {
    "name": "OLED Light",
    "command_topic": "tv/command/backlight",
    "state_topic": "tv/state/picture/backlight",
    "min": 0,
    "max": 100,
    "step": 1,
    "mode": "slider",
    "unit_of_measurement": "%",
    "icon": "mdi:brightness-6"}},
  {"type": "sensor", "id": "video_signal", "cat": "video", "conf": {
    "name": "Video Signal",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"Off\" if value_json.get('tvOff') else (value_json.get('signal') or \"Internal / Standby\") }}",
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ ((value_json.get('video_signal') or {}).get('attributes') or {}) | tojson }}",
    "icon": "mdi:video-input-hdmi",
    "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}"}},
  {"type": "sensor", "id": "audio", "cat": "controls", "conf": {
    "name": "Audio",
    "state_topic": "tv/telemetry",
    "value_template": "{{ (value_json.get('audio') or {}).get('state') if value_json.get('audio') else none }}",
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ ((value_json.get('audio') or {}).get('attributes') or {}) | tojson }}",
    "icon": "mdi:speaker",
    "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}"}},
  {"type": "switch", "id": "display_panel", "cat": "controls", "conf": {
    "name": "OLED Display Panel",
    "command_topic": "tv/command/screen",
    "state_topic": "tv/state/screen",
    "payload_on": "ON",
    "payload_off": "OFF",
    "icon": "mdi:television-ambient-light"}},
  {"type": "switch", "id": "mute", "cat": "controls", "conf": {
    "name": "Mute",
    "command_topic": "tv/command/mute",
    "state_topic": "tv/telemetry",
    "value_template": "{{ 'ON' if value_json.get('muted') else 'OFF' }}",
    "payload_on": "ON",
    "payload_off": "OFF",
    "icon": "mdi:volume-mute",
    "availability": [{"topic": "tv/status", "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"}, {"topic": "tv/telemetry", "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"}]}},
  {"type": "number", "id": "volume", "cat": "controls", "conf": {
    "name": "Volume",
    "command_topic": "tv/command/volume",
    "state_topic": "tv/telemetry",
    "value_template": "{{ value_json.get('volume') }}",
    "min": 0,
    "max": 100,
    "step": 1,
    "icon": "mdi:volume-high",
    "availability": [{"topic": "tv/status", "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"}, {"topic": "tv/telemetry", "value_template": "{{ \"online\" if (value_json.get('volume_control') or \"level\") == \"level\" else \"offline\" }}"}]}},
  {"type": "select", "id": "input", "cat": "controls", "conf": {
    "name": "Input",
    "command_topic": "tv/command/launch_app",
    "command_template": "{{ {\"YouTube\":\"youtube.leanback.v4\",\"Settings\":\"com.palm.app.settings\"}.get(value, value) }}",
    "state_topic": "tv/telemetry",
    "value_template": "{{ {\"youtube.leanback.v4\":\"YouTube\",\"com.palm.app.settings\":\"Settings\"}.get(value_json.get('app_id'), \"None\") }}",
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ {\"app_ids\":{\"YouTube\":\"youtube.leanback.v4\",\"Settings\":\"com.palm.app.settings\"}} | tojson }}",
    "options": ["YouTube", "Settings"],
    "icon": "mdi:video-input-hdmi"}},
  {"type": "text", "id": "screen_notification", "cat": "controls", "conf": {
    "name": "Screen Notification",
    "command_topic": "tv/command/toast",
    "icon": "mdi:message-text-outline",
    "mode": "text"}},
  {"type": "sensor", "id": "display_health", "cat": "oled", "conf": {
    "name": "Display Health",
    "state_topic": "tv/telemetry",
    "value_template": "{{ (value_json.get('display_health') or {}).get('state') if value_json.get('display_health') else none }}",
    "device_class": "enum",
    "options": ["ok", "maintenance due", "attention"],
    "json_attributes_topic": "tv/telemetry",
    "json_attributes_template": "{{ ((value_json.get('display_health') or {}).get('attributes') or {}) | tojson }}",
    "icon": "mdi:television-shimmer"}},
  {"type": "switch", "id": "oled_screen_shift", "cat": "oled", "conf": {
    "name": "OLED Screen Shift",
    "command_topic": "tv/command/screenShift",
    "state_topic": "tv/telemetry",
    "value_template": "{{ (\"ON\" if (value_json.get('oled') or {}).get('screen_shift') == \"on\" else \"OFF\") if value_json.get('oled') and (value_json.get('oled') or {}).get('screen_shift') else none }}",
    "payload_on": "on",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:arrow-all"}},
  {"type": "select", "id": "oled_logo_dimming", "cat": "oled", "conf": {
    "name": "OLED Logo Dimming",
    "command_topic": "tv/command/logoDimming",
    "state_topic": "tv/telemetry",
    "options": ["Off", "Light", "High"],
    "command_template": "{{ {\"Off\":\"off\",\"Light\":\"light\",\"High\":\"strong\"}[value] }}",
    "value_template": "{{ {\"off\":\"Off\",\"light\":\"Light\",\"strong\":\"High\"}.get((value_json.get('oled') or {}).get('logo_dimming'), \"Off\") if value_json.get('oled') and (value_json.get('oled') or {}).get('logo_dimming') else none }}",
    "icon": "mdi:television-guide"}},
  {"type": "switch", "id": "pixel_refresher_schedule", "cat": "oled", "conf": {
    "name": "Schedule Pixel Refresher",
    "command_topic": "tv/command/refresher",
    "state_topic": "tv/telemetry",
    "value_template": "{{ 'ON' if value_json.get('oled') and (value_json.get('oled') or {}).get('refresher_status') == 'Scheduled' else 'OFF' }}",
    "payload_on": "schedule",
    "payload_off": "cancel",
    "icon": "mdi:television-shimmer"}},
  {"type": "select", "id": "picture_mode", "cat": "controls", "conf": {
    "name": "Picture Mode",
    "command_topic": "tv/command/picture_mode",
    "state_topic": "tv/telemetry",
    "icon": "mdi:image-filter-black-white",
    "options": ["HDR Game", "HDR Vivid"],
    "command_template": "{{ {\"HDR Game\":\"hdrGame\",\"HDR Vivid\":\"hdrVivid\"}.get(value, value) }}",
    "value_template": "{{ {\"hdrGame\":\"HDR Game\",\"hdrVivid\":\"HDR Vivid\"}.get(((value_json.get('picture') or {}).get('mode_raw') if value_json.get('picture') else \"standard\"), \"None\") }}"}},
  {"type": "select", "id": "energy_saving", "cat": "controls", "conf": {
    "name": "Energy Saving Step",
    "command_topic": "tv/command/energySaving",
    "state_topic": "tv/state/picture/energySaving",
    "options": ["auto", "off", "min", "med", "max", "screen_off"],
    "icon": "mdi:brightness-auto"}},
  {"type": "select", "id": "sound_output", "cat": "controls", "conf": {
    "name": "Sound Output",
    "command_topic": "tv/command/sound_output",
    "state_topic": "tv/telemetry",
    "icon": "mdi:speaker",
    "options": ["TV Speaker", "HDMI ARC", "Optical", "Headphone / AUX", "Bluetooth", "TV Speaker + Optical", "TV Speaker + Bluetooth", "TV Speaker + HDMI ARC", "LG WOWCAST", "Mobile Phone", "WiSA Speakers", "External Speaker", "Line Out", "LG Sound Sync", "TV Speaker + Headphone"],
    "command_template": "{{ {\"TV Speaker\":\"tv_speaker\",\"HDMI ARC\":\"external_arc\",\"Optical\":\"optical\",\"Headphone / AUX\":\"headphone\",\"Bluetooth\":\"bt_soundbar\",\"TV Speaker + Optical\":\"tv_external_speaker\",\"TV Speaker + Bluetooth\":\"tv_speaker_bluetooth\",\"TV Speaker + HDMI ARC\":\"tv_speaker_external_arc\",\"LG WOWCAST\":\"wow_cast\",\"Mobile Phone\":\"mobile_phone\",\"WiSA Speakers\":\"wisa_speaker\",\"External Speaker\":\"external_speaker\",\"Line Out\":\"lineout\",\"LG Sound Sync\":\"soundbar\",\"TV Speaker + Headphone\":\"tv_speaker_headphone\"}.get(value, value) }}",
    "value_template": "{{ {\"tv_speaker\":\"TV Speaker\",\"external_arc\":\"HDMI ARC\",\"optical\":\"Optical\",\"external_optical\":\"Optical\",\"ext_speaker_optical\":\"Optical\",\"ext_speaker_builtin_lg_optical\":\"Optical\",\"ext_speaker_arc\":\"HDMI ARC\",\"headphone\":\"Headphone / AUX\",\"bt_soundbar\":\"Bluetooth\",\"tv_external_speaker\":\"TV Speaker + Optical\",\"tv_speaker_bluetooth\":\"TV Speaker + Bluetooth\",\"tv_speaker_bt_surround\":\"TV Speaker + Bluetooth\",\"tv_speaker_external_arc\":\"TV Speaker + HDMI ARC\",\"wow_cast\":\"LG WOWCAST\",\"mobile_phone\":\"Mobile Phone\",\"wisa_speaker\":\"WiSA Speakers\",\"external_speaker\":\"External Speaker\",\"lineout\":\"Line Out\",\"soundbar\":\"LG Sound Sync\",\"tv_speaker_headphone\":\"TV Speaker + Headphone\",\"internal\":\"TV Speaker\"}.get(((value_json.get('sound') or {}).get('output_raw') if value_json.get('sound') else \"tv_speaker\"), \"None\") }}"}},
  {"type": "select", "id": "bluetooth_reconnect", "cat": "controls", "conf": {
    "name": "Bluetooth Reconnect",
    "command_topic": "tv/command/bluetooth_reconnect",
    "state_topic": "tv/telemetry",
    "icon": "mdi:bluetooth-audio",
    "options": ["Off"],
    "command_template": "{{ {\"Off\":\"off\"}.get(value, value) }}",
    "value_template": "{{ {\"off\":\"Off\"}.get((value_json.get('bluetooth_reconnect') or 'off'), \"None\") }}"}},
  {"type": "select", "id": "sleep_timer", "cat": "diagnostics", "conf": {
    "name": "Sleep Timer",
    "command_topic": "tv/command/sleepTimer",
    "state_topic": "tv/telemetry",
    "options": ["Off", "10 min", "30 min", "60 min", "90 min", "120 min"],
    "command_template": "{{ {\"Off\":\"off\",\"10 min\":\"10\",\"30 min\":\"30\",\"60 min\":\"60\",\"90 min\":\"90\",\"120 min\":\"120\"}[value] }}",
    "value_template": "{{ {\"off\":\"Off\",\"10\":\"10 min\",\"30\":\"30 min\",\"60\":\"60 min\",\"90\":\"90 min\",\"120\":\"120 min\"}.get(value_json.get('sleepTimer'), \"Off\") }}",
    "icon": "mdi:timer-outline"}},
  {"type": "switch", "id": "on_timer", "cat": "diagnostics", "conf": {
    "name": "On Timer",
    "command_topic": "tv/command/powerTimer/on",
    "state_topic": "tv/telemetry",
    "json_attributes_topic": "tv/telemetry",
    "value_template": "{{ \"ON\" if ((value_json.get('powerTimers') or {}).get(\"on\") or {}).get(\"enabled\") else \"OFF\" }}",
    "json_attributes_template": "{% set t = (value_json.get('powerTimers') or {}).get(\"on\") %}{% set names = [\"Sunday\", \"Monday\", \"Tuesday\", \"Wednesday\", \"Thursday\", \"Friday\", \"Saturday\"] %}{% set ns = namespace(days=[]) %}{% for d in ((t.get(\"days\") or []) if t else []) %}{% set ns.days = ns.days + [names[d]] %}{% endfor %}{{ {\"time\": t.get(\"time\"), \"days\": ns.days} | tojson if t else \"{}\" }}",
    "payload_on": "on",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:alarm"}},
  {"type": "switch", "id": "off_timer", "cat": "diagnostics", "conf": {
    "name": "Off Timer",
    "command_topic": "tv/command/powerTimer/off",
    "state_topic": "tv/telemetry",
    "json_attributes_topic": "tv/telemetry",
    "value_template": "{{ \"ON\" if ((value_json.get('powerTimers') or {}).get(\"off\") or {}).get(\"enabled\") else \"OFF\" }}",
    "json_attributes_template": "{% set t = (value_json.get('powerTimers') or {}).get(\"off\") %}{% set names = [\"Sunday\", \"Monday\", \"Tuesday\", \"Wednesday\", \"Thursday\", \"Friday\", \"Saturday\"] %}{% set ns = namespace(days=[]) %}{% for d in ((t.get(\"days\") or []) if t else []) %}{% set ns.days = ns.days + [names[d]] %}{% endfor %}{{ {\"time\": t.get(\"time\"), \"days\": ns.days} | tojson if t else \"{}\" }}",
    "payload_on": "on",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:alarm-off"}},
  {"type": "switch", "id": "standby_light", "cat": "diagnostics", "conf": {
    "name": "Standby LED",
    "command_topic": "tv/command/standbyLight",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"ON\" if value_json.get('lights') and (value_json.get('lights') or {}).get('standby') else \"OFF\" }}",
    "payload_on": "on",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:led-on"}},
  {"type": "switch", "id": "logo_light", "cat": "diagnostics", "conf": {
    "name": "Logo Light",
    "command_topic": "tv/command/logoLight",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"ON\" if value_json.get('lights') and (value_json.get('lights') or {}).get('logo') else \"OFF\" }}",
    "payload_on": "on",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:television-ambient-light"}},
  {"type": "button", "id": "screensaver", "cat": "controls", "conf": {
    "name": "Start Screensaver",
    "command_topic": "tv/command/screensaver",
    "payload_press": "press",
    "icon": "mdi:television-shimmer"}},
  {"type": "binary_sensor", "id": "screen_saver_active", "cat": "controls", "conf": {
    "name": "Screen Saver",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"OFF\" if value_json.get('tvOff') else (\"ON\" if value_json.get('screenSaver') else \"OFF\") }}",
    "icon": "mdi:television-shimmer",
    "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}"}},
  {"type": "switch", "id": "ad_blocker", "cat": "diagnostics", "conf": {
    "name": "Ad & Telemetry Blocker",
    "command_topic": "tv/command/adblock",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"ON\" if value_json.get('privacy') and (value_json.get('privacy') or {}).get('adblock') and ((value_json.get('privacy') or {}).get('adblock') or {}).get('enabled') else \"OFF\" }}",
    "payload_on": "ads",
    "payload_off": "off",
    "state_on": "ON",
    "state_off": "OFF",
    "icon": "mdi:shield-check"}},
  {"type": "button", "id": "volume_up", "cat": "controls", "conf": {
    "name": "Volume Up",
    "command_topic": "tv/command/volumeStep",
    "payload_press": "1",
    "icon": "mdi:volume-plus",
    "availability": [{"topic": "tv/status", "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"}, {"topic": "tv/telemetry", "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"}],
    "enabled_by_default": false}},
  {"type": "button", "id": "volume_down", "cat": "controls", "conf": {
    "name": "Volume Down",
    "command_topic": "tv/command/volumeStep",
    "payload_press": "-1",
    "icon": "mdi:volume-minus",
    "availability": [{"topic": "tv/status", "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"}, {"topic": "tv/telemetry", "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"}],
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_up", "cat": "controls", "conf": {
    "name": "Remote Up",
    "command_topic": "tv/command/rcu",
    "payload_press": "up",
    "icon": "mdi:chevron-up",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_down", "cat": "controls", "conf": {
    "name": "Remote Down",
    "command_topic": "tv/command/rcu",
    "payload_press": "down",
    "icon": "mdi:chevron-down",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_left", "cat": "controls", "conf": {
    "name": "Remote Left",
    "command_topic": "tv/command/rcu",
    "payload_press": "left",
    "icon": "mdi:chevron-left",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_right", "cat": "controls", "conf": {
    "name": "Remote Right",
    "command_topic": "tv/command/rcu",
    "payload_press": "right",
    "icon": "mdi:chevron-right",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_ok", "cat": "controls", "conf": {
    "name": "Remote OK",
    "command_topic": "tv/command/rcu",
    "payload_press": "ok",
    "icon": "mdi:circle-medium",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_back", "cat": "controls", "conf": {
    "name": "Remote Back",
    "command_topic": "tv/command/rcu",
    "payload_press": "back",
    "icon": "mdi:keyboard-return",
    "enabled_by_default": false}},
  {"type": "button", "id": "remote_home", "cat": "controls", "conf": {
    "name": "Remote Home",
    "command_topic": "tv/command/rcu",
    "payload_press": "home",
    "icon": "mdi:home",
    "enabled_by_default": false}},
  {"type": "event", "id": "remote_button", "cat": "controls", "conf": {
    "name": "Remote Button",
    "state_topic": "tv/events/button",
    "event_types": ["red", "green", "yellow", "blue", "netflix", "amazon", "disneyplus", "lgchannels", "rakutentv", "movies", "alexa", "googleassistant", "voice"],
    "icon": "mdi:remote"}},
  {"type": "button", "id": "play", "cat": "controls", "conf": {
    "name": "Play",
    "command_topic": "tv/command/playback",
    "payload_press": "play",
    "icon": "mdi:play"}},
  {"type": "button", "id": "pause", "cat": "controls", "conf": {
    "name": "Pause",
    "command_topic": "tv/command/playback",
    "payload_press": "pause",
    "icon": "mdi:pause"}},
  {"type": "button", "id": "play_pause", "cat": "controls", "conf": {
    "name": "Play / Pause",
    "command_topic": "tv/command/playback",
    "payload_press": "playPause",
    "icon": "mdi:play-pause"}},
  {"type": "button", "id": "stop", "cat": "controls", "conf": {
    "name": "Stop",
    "command_topic": "tv/command/playback",
    "payload_press": "stop",
    "icon": "mdi:stop"}},
  {"type": "button", "id": "rewind", "cat": "controls", "conf": {
    "name": "Rewind",
    "command_topic": "tv/command/playback",
    "payload_press": "rewind",
    "icon": "mdi:rewind"}},
  {"type": "button", "id": "fast_forward", "cat": "controls", "conf": {
    "name": "Fast Forward",
    "command_topic": "tv/command/playback",
    "payload_press": "fastForward",
    "icon": "mdi:fast-forward"}},
  {"type": "button", "id": "restart", "cat": "controls", "conf": {
    "name": "Restart TV",
    "command_topic": "tv/command/reboot",
    "device_class": "restart",
    "icon": "mdi:restart"}},
  {"type": "switch", "id": "power_switch", "cat": "controls", "conf": {
    "name": "TV Power",
    "command_topic": "tv/command/power_switch",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"OFF\" if value_json.get('tvOff') else \"ON\" }}",
    "payload_on": "ON",
    "payload_off": "OFF",
    "icon": "mdi:power"}},
  {"type": "binary_sensor", "id": "power", "cat": "controls", "conf": {
    "name": "Power",
    "state_topic": "tv/telemetry",
    "value_template": "{{ \"OFF\" if value_json.get('tvOff') else \"ON\" }}",
    "device_class": "power",
    "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}"}},
  {"type": "select", "id": "sound_mode", "cat": "controls", "conf": {
    "name": "Sound Mode",
    "command_topic": "tv/command/lgs/soundMode",
    "state_topic": "tv/telemetry",
    "icon": "mdi:tune-vertical",
    "options": ["AI Sound Pro", "AI Sound", "Standard", "Clear Voice", "Cinema", "Sports", "Music", "Game Optimizer"],
    "command_template": "{{ {\"AI Sound Pro\":\"aiSoundPlus\",\"AI Sound\":\"aiSound\",\"Standard\":\"standard\",\"Clear Voice\":\"news\",\"Cinema\":\"movie\",\"Sports\":\"sports\",\"Music\":\"music\",\"Game Optimizer\":\"game\"}.get(value, value) }}",
    "value_template": "{{ {\"aiSoundPlus\":\"AI Sound Pro\",\"aiSound\":\"AI Sound\",\"standard\":\"Standard\",\"news\":\"Clear Voice\",\"movie\":\"Cinema\",\"sports\":\"Sports\",\"music\":\"Music\",\"game\":\"Game Optimizer\"}.get((value_json.get('lgs') or {}).get(\"soundMode\"), \"None\") }}"}},
  {"type": "switch", "id": "bluetooth_speaker_mode", "cat": "controls", "conf": {
    "name": "Bluetooth Speaker Mode",
    "command_topic": "tv/command/lgs/btSpeakerMode",
    "state_topic": "tv/telemetry",
    "icon": "mdi:bluetooth-audio",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"btSpeakerMode\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "simplink", "cat": "controls", "conf": {
    "name": "SIMPLINK (HDMI-CEC)",
    "command_topic": "tv/command/lgs/simplinkEnable",
    "state_topic": "tv/telemetry",
    "icon": "mdi:link-variant",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"simplinkEnable\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "auto_power_sync", "cat": "controls", "conf": {
    "name": "Auto Power Sync",
    "command_topic": "tv/command/lgs/simplinkAutoPowerOn",
    "state_topic": "tv/telemetry",
    "icon": "mdi:power-plug",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"simplinkAutoPowerOn\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "select", "id": "game_genre", "cat": "video", "conf": {
    "name": "Game Genre",
    "command_topic": "tv/command/lgs/gameGenre",
    "state_topic": "tv/telemetry",
    "icon": "mdi:gamepad-variant",
    "options": ["Standard", "First-person shooter", "Role-playing", "Real-time strategy", "Sports", "User"],
    "command_template": "{{ {\"Standard\":\"Standard\",\"First-person shooter\":\"FPS\",\"Role-playing\":\"RPG\",\"Real-time strategy\":\"RTS\",\"Sports\":\"Sports\",\"User\":\"USER\"}.get(value, value) }}",
    "value_template": "{{ {\"Standard\":\"Standard\",\"FPS\":\"First-person shooter\",\"RPG\":\"Role-playing\",\"RTS\":\"Real-time strategy\",\"Sports\":\"Sports\",\"USER\":\"User\"}.get((value_json.get('lgs') or {}).get(\"gameGenre\"), \"None\") }}"}},
  {"type": "select", "id": "prevent_input_delay", "cat": "video", "conf": {
    "name": "Prevent Input Delay",
    "command_topic": "tv/command/lgs/inputOptimization",
    "state_topic": "tv/telemetry",
    "icon": "mdi:timer-outline",
    "options": ["Standard", "Boost"],
    "command_template": "{{ {\"Standard\":\"auto\",\"Boost\":\"on\"}.get(value, value) }}",
    "value_template": "{{ {\"auto\":\"Standard\",\"on\":\"Boost\"}.get((value_json.get('lgs') or {}).get(\"inputOptimization\"), \"None\") }}"}},
  {"type": "switch", "id": "allm_setting", "cat": "video", "conf": {
    "name": "ALLM",
    "command_topic": "tv/command/lgs/enableALLM",
    "state_topic": "tv/telemetry",
    "icon": "mdi:gamepad-square",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"enableALLM\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "select", "id": "digital_sound_output", "cat": "controls", "conf": {
    "name": "Digital Sound Output",
    "command_topic": "tv/command/lgs/soundOutputDigital",
    "state_topic": "tv/telemetry",
    "icon": "mdi:surround-sound",
    "enabled_by_default": false,
    "entity_category": "config",
    "options": ["Auto", "PCM", "Pass Through"],
    "command_template": "{{ {\"Auto\":\"auto\",\"PCM\":\"pcm\",\"Pass Through\":\"passThrough\"}.get(value, value) }}",
    "value_template": "{{ {\"auto\":\"Auto\",\"pcm\":\"PCM\",\"passThrough\":\"Pass Through\"}.get((value_json.get('lgs') or {}).get(\"soundOutputDigital\"), \"None\") }}"}},
  {"type": "number", "id": "balance", "cat": "controls", "conf": {
    "name": "Balance",
    "command_topic": "tv/command/lgs/audioBalance",
    "state_topic": "tv/telemetry",
    "icon": "mdi:scale-balance",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ (value_json.get('lgs') or {}).get(\"audioBalance\") }}",
    "min": -50,
    "max": 50,
    "step": 1,
    "mode": "slider"}},
  {"type": "switch", "id": "automatic_volume", "cat": "controls", "conf": {
    "name": "Automatic Volume",
    "command_topic": "tv/command/lgs/autoVolume",
    "state_topic": "tv/telemetry",
    "icon": "mdi:volume-equal",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"autoVolume\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "earc", "cat": "controls", "conf": {
    "name": "eARC",
    "command_topic": "tv/command/lgs/eArcSupport",
    "state_topic": "tv/telemetry",
    "icon": "mdi:audio-input-rca",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"eArcSupport\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "ip_control", "cat": "controls", "conf": {
    "name": "IP Control",
    "command_topic": "tv/command/lgs/ipControl",
    "state_topic": "tv/telemetry",
    "icon": "mdi:lan",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"ipControl\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "vrr_gsync", "cat": "video", "conf": {
    "name": "VRR & G-Sync",
    "command_topic": "tv/command/lgs/gameOptimization",
    "state_topic": "tv/telemetry",
    "icon": "mdi:sync",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"gameOptimization\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "freesync_premium", "cat": "video", "conf": {
    "name": "AMD FreeSync Premium",
    "command_topic": "tv/command/lgs/freesync",
    "state_topic": "tv/telemetry",
    "icon": "mdi:sync",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"freesync\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "select", "id": "dark_room_mode", "cat": "video", "conf": {
    "name": "Dark Room Mode",
    "command_topic": "tv/command/lgs/darkMode",
    "state_topic": "tv/telemetry",
    "icon": "mdi:weather-night",
    "enabled_by_default": false,
    "entity_category": "config",
    "options": ["Off", "Level 1", "Level 2"],
    "command_template": "{{ {\"Off\":\"off\",\"Level 1\":\"level1\",\"Level 2\":\"level2\"}.get(value, value) }}",
    "value_template": "{{ {\"off\":\"Off\",\"level1\":\"Level 1\",\"level2\":\"Level 2\"}.get((value_json.get('lgs') or {}).get(\"darkMode\"), \"None\") }}"}},
  {"type": "number", "id": "black_stabilizer", "cat": "video", "conf": {
    "name": "Black Stabilizer",
    "command_topic": "tv/command/lgs/blackStabilizer",
    "state_topic": "tv/telemetry",
    "icon": "mdi:brightness-4",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ (value_json.get('lgs') or {}).get(\"blackStabilizer\") }}",
    "min": 0,
    "max": 20,
    "step": 1,
    "mode": "slider"}},
  {"type": "number", "id": "white_stabilizer", "cat": "video", "conf": {
    "name": "White Stabilizer",
    "command_topic": "tv/command/lgs/whiteStabilizer",
    "state_topic": "tv/telemetry",
    "icon": "mdi:brightness-5",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ (value_json.get('lgs') or {}).get(\"whiteStabilizer\") }}",
    "min": 0,
    "max": 20,
    "step": 1,
    "mode": "slider"}},
  {"type": "switch", "id": "ai_game_sound", "cat": "video", "conf": {
    "name": "AI Game Sound",
    "command_topic": "tv/command/lgs/aigamesound",
    "state_topic": "tv/telemetry",
    "icon": "mdi:speaker-wireless",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aigamesound\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "screen_saver_ads", "cat": "diagnostics", "conf": {
    "name": "Screen Saver Ads",
    "command_topic": "tv/command/lgs/screenSaverAd",
    "state_topic": "tv/telemetry",
    "icon": "mdi:advertisements",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"screenSaverAd\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "home_sponsored_tiles", "cat": "diagnostics", "conf": {
    "name": "Sponsored Tiles on Home",
    "command_topic": "tv/command/lgs/homePromotion",
    "state_topic": "tv/telemetry",
    "icon": "mdi:advertisements",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"homePromotion\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "home_recommendations", "cat": "diagnostics", "conf": {
    "name": "Recommendations on Home",
    "command_topic": "tv/command/lgs/contentRecommendation",
    "state_topic": "tv/telemetry",
    "icon": "mdi:advertisements",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"contentRecommendation\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "ads_while_watching", "cat": "diagnostics", "conf": {
    "name": "Ads While Watching",
    "command_topic": "tv/command/lgs/livePromotion",
    "state_topic": "tv/telemetry",
    "icon": "mdi:advertisements",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"livePromotion\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "smart_tips", "cat": "diagnostics", "conf": {
    "name": "Smart Tips",
    "command_topic": "tv/command/lgs/aiNudge",
    "state_topic": "tv/telemetry",
    "icon": "mdi:lightbulb-outline",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aiNudge\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}},
  {"type": "switch", "id": "smart_tips_in_settings", "cat": "diagnostics", "conf": {
    "name": "Smart Tips in Settings",
    "command_topic": "tv/command/lgs/aiSettingsNudge",
    "state_topic": "tv/telemetry",
    "icon": "mdi:lightbulb-outline",
    "enabled_by_default": false,
    "entity_category": "config",
    "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aiSettingsNudge\") else \"OFF\" }}",
    "payload_on": "ON",
    "payload_off": "OFF"}}
])GHJSON";

const char *const kAvailableWhileOff =
    "{{ 'online' if value in ['online', 'off'] else 'offline' }}";

Json device() {
    Json value = Json::object();
    Json identifiers = Json::array();
    identifiers.add(Json::text("lg_tv"));
    value.set("identifiers", identifiers);
    value.set("name", Json::text("LG webOS TV"));
    value.set("model", Json::text("webOS TV"));
    value.set("manufacturer", Json::text("LG"));
    value.set("sw_version", Json::text("webOS (cleantv)"));
    return value;
}

// The ids, the device and availability. An entity with its own availability list (the volume
// controls, which also follow the telemetry) needs all of them online; any other is online with
// the TV, or also while it is off unless it names a template of its own.
Json complete(const Json &entity) {
    const std::string type = entity["type"].string();
    const std::string id = entity["id"].string();
    const Json own = entity["conf"];
    Json conf = Json::object();
    for (const std::string &key : own.keys())
        if (key != "availability_template")
            conf.set(key, own[key]);
    conf.set("unique_id", Json::text("lg_tv_" + id));
    conf.set("default_entity_id", Json::text(type + ".lg_tv_" + id));
    conf.set("device", device());
    if (own.has("availability")) {
        conf.set("availability_mode", Json::text("all"));
    } else {
        conf.set("availability_topic", Json::text("tv/status"));
        conf.set("availability_template", own.has("availability_template")
                                              ? own["availability_template"]
                                              : Json::text(kAvailableWhileOff));
        conf.set("payload_available", Json::text("online"));
        conf.set("payload_not_available", Json::text("offline"));
    }
    Json result = Json::object();
    result.set("type", Json::text(type));
    result.set("id", Json::text(id));
    result.set("cat", entity["cat"]);
    result.set("conf", conf);
    return result;
}

} // namespace

Json haDiscoveryTemplates() {
    static const Json templates = [] {
        Json all = Json::array();
        for (const Json &entity : Json::parse(kEntities).items())
            all.add(complete(entity));
        return all;
    }();
    return templates;
}

} // namespace daemon
} // namespace cleantv
