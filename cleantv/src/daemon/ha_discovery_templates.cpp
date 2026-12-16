#include "daemon/ha_discovery.hpp"

namespace cleantv { namespace daemon {
namespace {
const Json &templates() {
    // Generated from scripts/discovery-configs.js using the C2 settings fixture.
    static const Json value = Json::parse(R"GHJSON([
  {
    "type": "sensor",
    "id": "system_health",
    "conf": {
      "name": "System Health",
      "state_topic": "tv/telemetry",
      "value_template": "{{ (value_json.get('system_health') or {}).get('state') if value_json.get('system_health') else none }}",
      "device_class": "enum",
      "options": [
        "ok",
        "warning"
      ],
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('system_health') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:chip",
      "unique_id": "lg_tv_system_health",
      "default_entity_id": "sensor.lg_tv_system_health",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "sensor",
    "id": "play_state",
    "conf": {
      "name": "Player State",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"Off\" if value_json.get('tvOff') else ((value_json.get('media') or {}).get('state') if value_json.get('media') else None) }}",
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('play_state') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:play-pause",
      "unique_id": "lg_tv_play_state",
      "default_entity_id": "sensor.lg_tv_play_state",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "number",
    "id": "oled_light",
    "conf": {
      "name": "OLED Light",
      "command_topic": "tv/command/backlight",
      "state_topic": "tv/state/picture/backlight",
      "min": 0,
      "max": 100,
      "step": 1,
      "mode": "slider",
      "unit_of_measurement": "%",
      "icon": "mdi:brightness-6",
      "unique_id": "lg_tv_oled_light",
      "default_entity_id": "number.lg_tv_oled_light",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "sensor",
    "id": "video_signal",
    "conf": {
      "name": "Video Signal",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"Off\" if value_json.get('tvOff') else (value_json.get('signal') or \"Internal / Standby\") }}",
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('video_signal') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:video-input-hdmi",
      "unique_id": "lg_tv_video_signal",
      "default_entity_id": "sensor.lg_tv_video_signal",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "sensor",
    "id": "audio",
    "conf": {
      "name": "Audio",
      "state_topic": "tv/telemetry",
      "value_template": "{{ (value_json.get('audio') or {}).get('state') if value_json.get('audio') else none }}",
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('audio') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:speaker",
      "unique_id": "lg_tv_audio",
      "default_entity_id": "sensor.lg_tv_audio",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "sensor",
    "id": "watch_time",
    "conf": {
      "name": "Watch Time Today",
      "state_topic": "tv/telemetry",
      "value_template": "{{ (value_json.get('watch_time') or {}).get('state') if value_json.get('watch_time') else none }}",
      "unit_of_measurement": "min",
      "device_class": "duration",
      "state_class": "total_increasing",
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('watch_time') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:television-classic",
      "unique_id": "lg_tv_watch_time",
      "default_entity_id": "sensor.lg_tv_watch_time",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "display_panel",
    "conf": {
      "name": "OLED Display Panel",
      "command_topic": "tv/command/screen",
      "state_topic": "tv/state/screen",
      "payload_on": "ON",
      "payload_off": "OFF",
      "icon": "mdi:television-ambient-light",
      "unique_id": "lg_tv_display_panel",
      "default_entity_id": "switch.lg_tv_display_panel",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "mute",
    "conf": {
      "name": "Mute",
      "command_topic": "tv/command/mute",
      "state_topic": "tv/telemetry",
      "value_template": "{{ 'ON' if value_json.get('muted') else 'OFF' }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "icon": "mdi:volume-mute",
      "availability": [
        {
          "topic": "tv/status",
          "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"
        },
        {
          "topic": "tv/telemetry",
          "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"
        }
      ],
      "unique_id": "lg_tv_mute",
      "default_entity_id": "switch.lg_tv_mute",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_mode": "all"
    }
  },
  {
    "type": "number",
    "id": "volume",
    "conf": {
      "name": "Volume",
      "command_topic": "tv/command/volume",
      "state_topic": "tv/telemetry",
      "value_template": "{{ value_json.get('volume') }}",
      "min": 0,
      "max": 100,
      "step": 1,
      "icon": "mdi:volume-high",
      "availability": [
        {
          "topic": "tv/status",
          "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"
        },
        {
          "topic": "tv/telemetry",
          "value_template": "{{ \"online\" if (value_json.get('volume_control') or \"level\") == \"level\" else \"offline\" }}"
        }
      ],
      "unique_id": "lg_tv_volume",
      "default_entity_id": "number.lg_tv_volume",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_mode": "all"
    }
  },
  {
    "type": "select",
    "id": "input_source",
    "conf": {
      "name": "Input Source",
      "command_topic": "tv/command/input",
      "state_topic": "tv/telemetry",
      "icon": "mdi:video-input-hdmi",
      "options": [
        "HDMI 1",
        "HDMI 2",
        "HDMI 3",
        "HDMI 4",
        "Live TV"
      ],
      "command_template": "{{ {\"HDMI 1\":\"hdmi1\",\"HDMI 2\":\"hdmi2\",\"HDMI 3\":\"hdmi3\",\"HDMI 4\":\"hdmi4\",\"Live TV\":\"livetv\"}.get(value, value) }}",
      "value_template": "{{ {\"hdmi1\":\"HDMI 1\",\"hdmi2\":\"HDMI 2\",\"hdmi3\":\"HDMI 3\",\"hdmi4\":\"HDMI 4\",\"livetv\":\"Live TV\"}.get(value_json.get('app'), \"None\") }}",
      "unique_id": "lg_tv_input_source",
      "default_entity_id": "select.lg_tv_input_source",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "text",
    "id": "screen_notification",
    "conf": {
      "name": "Screen Notification",
      "command_topic": "tv/command/toast",
      "icon": "mdi:message-text-outline",
      "mode": "text",
      "unique_id": "lg_tv_screen_notification",
      "default_entity_id": "text.lg_tv_screen_notification",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "sensor",
    "id": "display_health",
    "conf": {
      "name": "Display Health",
      "state_topic": "tv/telemetry",
      "value_template": "{{ (value_json.get('display_health') or {}).get('state') if value_json.get('display_health') else none }}",
      "device_class": "enum",
      "options": [
        "ok",
        "maintenance due",
        "attention"
      ],
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ ((value_json.get('display_health') or {}).get('attributes') or {}) | tojson }}",
      "icon": "mdi:television-shimmer",
      "unique_id": "lg_tv_display_health",
      "default_entity_id": "sensor.lg_tv_display_health",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "oled_screen_shift",
    "conf": {
      "name": "OLED Screen Shift",
      "command_topic": "tv/command/screenShift",
      "state_topic": "tv/telemetry",
      "value_template": "{{ (\"ON\" if (value_json.get('oled') or {}).get('screen_shift') == \"on\" else \"OFF\") if value_json.get('oled') and (value_json.get('oled') or {}).get('screen_shift') else none }}",
      "payload_on": "on",
      "payload_off": "off",
      "state_on": "ON",
      "state_off": "OFF",
      "icon": "mdi:arrow-all",
      "unique_id": "lg_tv_oled_screen_shift",
      "default_entity_id": "switch.lg_tv_oled_screen_shift",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "oled_logo_dimming",
    "conf": {
      "name": "OLED Logo Dimming",
      "command_topic": "tv/command/logoDimming",
      "state_topic": "tv/telemetry",
      "options": [
        "Off",
        "Light",
        "High"
      ],
      "command_template": "{{ {\"Off\":\"off\",\"Light\":\"light\",\"High\":\"strong\"}[value] }}",
      "value_template": "{{ {\"off\":\"Off\",\"light\":\"Light\",\"strong\":\"High\"}.get((value_json.get('oled') or {}).get('logo_dimming'), \"Off\") if value_json.get('oled') and (value_json.get('oled') or {}).get('logo_dimming') else none }}",
      "icon": "mdi:television-guide",
      "unique_id": "lg_tv_oled_logo_dimming",
      "default_entity_id": "select.lg_tv_oled_logo_dimming",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "pixel_refresher_schedule",
    "conf": {
      "name": "Schedule Pixel Refresher",
      "command_topic": "tv/command/refresher",
      "state_topic": "tv/telemetry",
      "value_template": "{{ 'ON' if value_json.get('oled') and (value_json.get('oled') or {}).get('refresher_status') == 'Scheduled' else 'OFF' }}",
      "payload_on": "schedule",
      "payload_off": "cancel",
      "icon": "mdi:television-shimmer",
      "unique_id": "lg_tv_pixel_refresher_schedule",
      "default_entity_id": "switch.lg_tv_pixel_refresher_schedule",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "picture_mode",
    "conf": {
      "name": "Picture Mode",
      "command_topic": "tv/command/picture_mode",
      "state_topic": "tv/telemetry",
      "icon": "mdi:image-filter-black-white",
      "options": [
        "HDR Game",
        "HDR Vivid"
      ],
      "command_template": "{{ {\"HDR Game\":\"hdrGame\",\"HDR Vivid\":\"hdrVivid\"}.get(value, value) }}",
      "value_template": "{{ {\"hdrGame\":\"HDR Game\",\"hdrVivid\":\"HDR Vivid\"}.get(((value_json.get('picture') or {}).get('mode_raw') if value_json.get('picture') else \"standard\"), \"None\") }}",
      "unique_id": "lg_tv_picture_mode",
      "default_entity_id": "select.lg_tv_picture_mode",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "energy_saving",
    "conf": {
      "name": "Energy Saving Step",
      "command_topic": "tv/command/energySaving",
      "state_topic": "tv/state/picture/energySaving",
      "options": [
        "auto",
        "off",
        "min",
        "med",
        "max",
        "screen_off"
      ],
      "icon": "mdi:brightness-auto",
      "unique_id": "lg_tv_energy_saving",
      "default_entity_id": "select.lg_tv_energy_saving",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "sound_output",
    "conf": {
      "name": "Sound Output",
      "command_topic": "tv/command/sound_output",
      "state_topic": "tv/telemetry",
      "icon": "mdi:speaker",
      "options": [
        "TV Speaker",
        "HDMI ARC",
        "Optical",
        "Headphone / AUX",
        "Bluetooth",
        "TV Speaker + Optical",
        "TV Speaker + Bluetooth",
        "TV Speaker + HDMI ARC",
        "LG WOWCAST",
        "Mobile Phone",
        "WiSA Speakers",
        "External Speaker",
        "Line Out",
        "LG Sound Sync",
        "TV Speaker + Headphone"
      ],
      "command_template": "{{ {\"TV Speaker\":\"tv_speaker\",\"HDMI ARC\":\"external_arc\",\"Optical\":\"optical\",\"Headphone / AUX\":\"headphone\",\"Bluetooth\":\"bt_soundbar\",\"TV Speaker + Optical\":\"tv_external_speaker\",\"TV Speaker + Bluetooth\":\"tv_speaker_bluetooth\",\"TV Speaker + HDMI ARC\":\"tv_speaker_external_arc\",\"LG WOWCAST\":\"wow_cast\",\"Mobile Phone\":\"mobile_phone\",\"WiSA Speakers\":\"wisa_speaker\",\"External Speaker\":\"external_speaker\",\"Line Out\":\"lineout\",\"LG Sound Sync\":\"soundbar\",\"TV Speaker + Headphone\":\"tv_speaker_headphone\"}.get(value, value) }}",
      "value_template": "{{ {\"tv_speaker\":\"TV Speaker\",\"external_arc\":\"HDMI ARC\",\"optical\":\"Optical\",\"external_optical\":\"Optical\",\"ext_speaker_optical\":\"Optical\",\"ext_speaker_builtin_lg_optical\":\"Optical\",\"ext_speaker_arc\":\"HDMI ARC\",\"headphone\":\"Headphone / AUX\",\"bt_soundbar\":\"Bluetooth\",\"tv_external_speaker\":\"TV Speaker + Optical\",\"tv_speaker_bluetooth\":\"TV Speaker + Bluetooth\",\"tv_speaker_bt_surround\":\"TV Speaker + Bluetooth\",\"tv_speaker_external_arc\":\"TV Speaker + HDMI ARC\",\"wow_cast\":\"LG WOWCAST\",\"mobile_phone\":\"Mobile Phone\",\"wisa_speaker\":\"WiSA Speakers\",\"external_speaker\":\"External Speaker\",\"lineout\":\"Line Out\",\"soundbar\":\"LG Sound Sync\",\"tv_speaker_headphone\":\"TV Speaker + Headphone\",\"internal\":\"TV Speaker\"}.get(((value_json.get('sound') or {}).get('output_raw') if value_json.get('sound') else \"tv_speaker\"), \"None\") }}",
      "unique_id": "lg_tv_sound_output",
      "default_entity_id": "select.lg_tv_sound_output",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "app",
    "conf": {
      "name": "Launch App",
      "command_topic": "tv/command/launch_app",
      "command_template": "{{ {\"YouTube\":\"youtube.leanback.v4\",\"Settings\":\"com.palm.app.settings\"}.get(value, value) }}",
      "state_topic": "tv/telemetry",
      "value_template": "{{ {\"youtube.leanback.v4\":\"YouTube\",\"com.palm.app.settings\":\"Settings\"}.get(value_json.get('app_id'), \"None\") }}",
      "json_attributes_topic": "tv/telemetry",
      "json_attributes_template": "{{ {\"app_ids\":{\"YouTube\":\"youtube.leanback.v4\",\"Settings\":\"com.palm.app.settings\"}} | tojson }}",
      "options": [
        "YouTube",
        "Settings"
      ],
      "icon": "mdi:apps",
      "unique_id": "lg_tv_app",
      "default_entity_id": "select.lg_tv_app",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "sleep_timer",
    "conf": {
      "name": "Sleep Timer",
      "command_topic": "tv/command/sleepTimer",
      "state_topic": "tv/telemetry",
      "options": [
        "Off",
        "10 min",
        "30 min",
        "60 min",
        "90 min",
        "120 min"
      ],
      "command_template": "{{ {\"Off\":\"off\",\"10 min\":\"10\",\"30 min\":\"30\",\"60 min\":\"60\",\"90 min\":\"90\",\"120 min\":\"120\"}[value] }}",
      "value_template": "{{ {\"off\":\"Off\",\"10\":\"10 min\",\"30\":\"30 min\",\"60\":\"60 min\",\"90\":\"90 min\",\"120\":\"120 min\"}.get(value_json.get('sleepTimer'), \"Off\") }}",
      "icon": "mdi:timer-outline",
      "unique_id": "lg_tv_sleep_timer",
      "default_entity_id": "select.lg_tv_sleep_timer",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "on_timer",
    "conf": {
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
      "icon": "mdi:alarm",
      "unique_id": "lg_tv_on_timer",
      "default_entity_id": "switch.lg_tv_on_timer",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "off_timer",
    "conf": {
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
      "icon": "mdi:alarm-off",
      "unique_id": "lg_tv_off_timer",
      "default_entity_id": "switch.lg_tv_off_timer",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "standby_light",
    "conf": {
      "name": "Standby LED",
      "command_topic": "tv/command/standbyLight",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"ON\" if value_json.get('lights') and (value_json.get('lights') or {}).get('standby') else \"OFF\" }}",
      "payload_on": "on",
      "payload_off": "off",
      "state_on": "ON",
      "state_off": "OFF",
      "icon": "mdi:led-on",
      "unique_id": "lg_tv_standby_light",
      "default_entity_id": "switch.lg_tv_standby_light",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "logo_light",
    "conf": {
      "name": "Logo Light",
      "command_topic": "tv/command/logoLight",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"ON\" if value_json.get('lights') and (value_json.get('lights') or {}).get('logo') else \"OFF\" }}",
      "payload_on": "on",
      "payload_off": "off",
      "state_on": "ON",
      "state_off": "OFF",
      "icon": "mdi:television-ambient-light",
      "unique_id": "lg_tv_logo_light",
      "default_entity_id": "switch.lg_tv_logo_light",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "screensaver",
    "conf": {
      "name": "Start Screensaver",
      "command_topic": "tv/command/screensaver",
      "payload_press": "press",
      "icon": "mdi:television-shimmer",
      "unique_id": "lg_tv_screensaver",
      "default_entity_id": "button.lg_tv_screensaver",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "binary_sensor",
    "id": "screen_saver_active",
    "conf": {
      "name": "Screen Saver",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"OFF\" if value_json.get('tvOff') else (\"ON\" if value_json.get('screenSaver') else \"OFF\") }}",
      "icon": "mdi:television-shimmer",
      "unique_id": "lg_tv_screen_saver_active",
      "default_entity_id": "binary_sensor.lg_tv_screen_saver_active",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "ad_blocker",
    "conf": {
      "name": "Ad & Telemetry Blocker",
      "command_topic": "tv/command/adblock",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"ON\" if value_json.get('privacy') and (value_json.get('privacy') or {}).get('adblock') and ((value_json.get('privacy') or {}).get('adblock') or {}).get('enabled') else \"OFF\" }}",
      "payload_on": "ads",
      "payload_off": "off",
      "state_on": "ON",
      "state_off": "OFF",
      "icon": "mdi:shield-check",
      "unique_id": "lg_tv_ad_blocker",
      "default_entity_id": "switch.lg_tv_ad_blocker",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "volume_up",
    "conf": {
      "name": "Volume Up",
      "command_topic": "tv/command/volumeStep",
      "payload_press": "1",
      "icon": "mdi:volume-plus",
      "availability": [
        {
          "topic": "tv/status",
          "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"
        },
        {
          "topic": "tv/telemetry",
          "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"
        }
      ],
      "enabled_by_default": false,
      "unique_id": "lg_tv_volume_up",
      "default_entity_id": "button.lg_tv_volume_up",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_mode": "all"
    }
  },
  {
    "type": "button",
    "id": "volume_down",
    "conf": {
      "name": "Volume Down",
      "command_topic": "tv/command/volumeStep",
      "payload_press": "-1",
      "icon": "mdi:volume-minus",
      "availability": [
        {
          "topic": "tv/status",
          "value_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}"
        },
        {
          "topic": "tv/telemetry",
          "value_template": "{{ \"offline\" if value_json.get('volume_control') == \"none\" else \"online\" }}"
        }
      ],
      "enabled_by_default": false,
      "unique_id": "lg_tv_volume_down",
      "default_entity_id": "button.lg_tv_volume_down",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_mode": "all"
    }
  },
  {
    "type": "button",
    "id": "remote_up",
    "conf": {
      "name": "Remote Up",
      "command_topic": "tv/command/rcu",
      "payload_press": "up",
      "icon": "mdi:chevron-up",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_up",
      "default_entity_id": "button.lg_tv_remote_up",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_down",
    "conf": {
      "name": "Remote Down",
      "command_topic": "tv/command/rcu",
      "payload_press": "down",
      "icon": "mdi:chevron-down",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_down",
      "default_entity_id": "button.lg_tv_remote_down",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_left",
    "conf": {
      "name": "Remote Left",
      "command_topic": "tv/command/rcu",
      "payload_press": "left",
      "icon": "mdi:chevron-left",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_left",
      "default_entity_id": "button.lg_tv_remote_left",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_right",
    "conf": {
      "name": "Remote Right",
      "command_topic": "tv/command/rcu",
      "payload_press": "right",
      "icon": "mdi:chevron-right",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_right",
      "default_entity_id": "button.lg_tv_remote_right",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_ok",
    "conf": {
      "name": "Remote OK",
      "command_topic": "tv/command/rcu",
      "payload_press": "ok",
      "icon": "mdi:circle-medium",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_ok",
      "default_entity_id": "button.lg_tv_remote_ok",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_back",
    "conf": {
      "name": "Remote Back",
      "command_topic": "tv/command/rcu",
      "payload_press": "back",
      "icon": "mdi:keyboard-return",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_back",
      "default_entity_id": "button.lg_tv_remote_back",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "remote_home",
    "conf": {
      "name": "Remote Home",
      "command_topic": "tv/command/rcu",
      "payload_press": "home",
      "icon": "mdi:home",
      "enabled_by_default": false,
      "unique_id": "lg_tv_remote_home",
      "default_entity_id": "button.lg_tv_remote_home",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "event",
    "id": "remote_button",
    "conf": {
      "name": "Remote Button",
      "state_topic": "tv/events/button",
      "event_types": [
        "red",
        "green",
        "yellow",
        "blue",
        "netflix",
        "amazon",
        "disneyplus",
        "lgchannels",
        "rakutentv",
        "movies",
        "alexa",
        "googleassistant",
        "voice"
      ],
      "icon": "mdi:remote",
      "unique_id": "lg_tv_remote_button",
      "default_entity_id": "event.lg_tv_remote_button",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "play",
    "conf": {
      "name": "Play",
      "command_topic": "tv/command/playback",
      "payload_press": "play",
      "icon": "mdi:play",
      "unique_id": "lg_tv_play",
      "default_entity_id": "button.lg_tv_play",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "pause",
    "conf": {
      "name": "Pause",
      "command_topic": "tv/command/playback",
      "payload_press": "pause",
      "icon": "mdi:pause",
      "unique_id": "lg_tv_pause",
      "default_entity_id": "button.lg_tv_pause",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "play_pause",
    "conf": {
      "name": "Play / Pause",
      "command_topic": "tv/command/playback",
      "payload_press": "playPause",
      "icon": "mdi:play-pause",
      "unique_id": "lg_tv_play_pause",
      "default_entity_id": "button.lg_tv_play_pause",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "stop",
    "conf": {
      "name": "Stop",
      "command_topic": "tv/command/playback",
      "payload_press": "stop",
      "icon": "mdi:stop",
      "unique_id": "lg_tv_stop",
      "default_entity_id": "button.lg_tv_stop",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "rewind",
    "conf": {
      "name": "Rewind",
      "command_topic": "tv/command/playback",
      "payload_press": "rewind",
      "icon": "mdi:rewind",
      "unique_id": "lg_tv_rewind",
      "default_entity_id": "button.lg_tv_rewind",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "fast_forward",
    "conf": {
      "name": "Fast Forward",
      "command_topic": "tv/command/playback",
      "payload_press": "fastForward",
      "icon": "mdi:fast-forward",
      "unique_id": "lg_tv_fast_forward",
      "default_entity_id": "button.lg_tv_fast_forward",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "button",
    "id": "restart",
    "conf": {
      "name": "Restart TV",
      "command_topic": "tv/command/reboot",
      "device_class": "restart",
      "icon": "mdi:restart",
      "unique_id": "lg_tv_restart",
      "default_entity_id": "button.lg_tv_restart",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "power_switch",
    "conf": {
      "name": "TV Power",
      "command_topic": "tv/command/power_switch",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"OFF\" if value_json.get('tvOff') else \"ON\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "icon": "mdi:power",
      "unique_id": "lg_tv_power_switch",
      "default_entity_id": "switch.lg_tv_power_switch",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "piccap",
    "conf": {
      "name": "PicCap Capture",
      "command_topic": "tv/command/piccap/power",
      "state_topic": "tv/state/piccap/power",
      "payload_on": "ON",
      "payload_off": "OFF",
      "icon": "mdi:television-ambient-light",
      "unique_id": "lg_tv_piccap",
      "default_entity_id": "switch.lg_tv_piccap",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "binary_sensor",
    "id": "power",
    "conf": {
      "name": "Power",
      "state_topic": "tv/telemetry",
      "value_template": "{{ \"OFF\" if value_json.get('tvOff') else \"ON\" }}",
      "device_class": "power",
      "unique_id": "lg_tv_power",
      "default_entity_id": "binary_sensor.lg_tv_power",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'offline' if value == 'offline' else 'online' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "sound_mode",
    "conf": {
      "name": "Sound Mode",
      "command_topic": "tv/command/lgs/soundMode",
      "state_topic": "tv/telemetry",
      "icon": "mdi:tune-vertical",
      "options": [
        "AI Sound Pro",
        "AI Sound",
        "Standard",
        "Clear Voice",
        "Cinema",
        "Sports",
        "Music",
        "Game Optimizer"
      ],
      "command_template": "{{ {\"AI Sound Pro\":\"aiSoundPlus\",\"AI Sound\":\"aiSound\",\"Standard\":\"standard\",\"Clear Voice\":\"news\",\"Cinema\":\"movie\",\"Sports\":\"sports\",\"Music\":\"music\",\"Game Optimizer\":\"game\"}.get(value, value) }}",
      "value_template": "{{ {\"aiSoundPlus\":\"AI Sound Pro\",\"aiSound\":\"AI Sound\",\"standard\":\"Standard\",\"news\":\"Clear Voice\",\"movie\":\"Cinema\",\"sports\":\"Sports\",\"music\":\"Music\",\"game\":\"Game Optimizer\"}.get((value_json.get('lgs') or {}).get(\"soundMode\"), \"None\") }}",
      "unique_id": "lg_tv_sound_mode",
      "default_entity_id": "select.lg_tv_sound_mode",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "bluetooth_speaker_mode",
    "conf": {
      "name": "Bluetooth Speaker Mode",
      "command_topic": "tv/command/lgs/btSpeakerMode",
      "state_topic": "tv/telemetry",
      "icon": "mdi:bluetooth-audio",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"btSpeakerMode\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_bluetooth_speaker_mode",
      "default_entity_id": "switch.lg_tv_bluetooth_speaker_mode",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "simplink",
    "conf": {
      "name": "SIMPLINK (HDMI-CEC)",
      "command_topic": "tv/command/lgs/simplinkEnable",
      "state_topic": "tv/telemetry",
      "icon": "mdi:link-variant",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"simplinkEnable\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_simplink",
      "default_entity_id": "switch.lg_tv_simplink",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "auto_power_sync",
    "conf": {
      "name": "Auto Power Sync",
      "command_topic": "tv/command/lgs/simplinkAutoPowerOn",
      "state_topic": "tv/telemetry",
      "icon": "mdi:power-plug",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"simplinkAutoPowerOn\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_auto_power_sync",
      "default_entity_id": "switch.lg_tv_auto_power_sync",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "game_genre",
    "conf": {
      "name": "Game Genre",
      "command_topic": "tv/command/lgs/gameGenre",
      "state_topic": "tv/telemetry",
      "icon": "mdi:gamepad-variant",
      "options": [
        "Standard",
        "First-person shooter",
        "Role-playing",
        "Real-time strategy",
        "Sports",
        "User"
      ],
      "command_template": "{{ {\"Standard\":\"Standard\",\"First-person shooter\":\"FPS\",\"Role-playing\":\"RPG\",\"Real-time strategy\":\"RTS\",\"Sports\":\"Sports\",\"User\":\"USER\"}.get(value, value) }}",
      "value_template": "{{ {\"Standard\":\"Standard\",\"FPS\":\"First-person shooter\",\"RPG\":\"Role-playing\",\"RTS\":\"Real-time strategy\",\"Sports\":\"Sports\",\"USER\":\"User\"}.get((value_json.get('lgs') or {}).get(\"gameGenre\"), \"None\") }}",
      "unique_id": "lg_tv_game_genre",
      "default_entity_id": "select.lg_tv_game_genre",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "prevent_input_delay",
    "conf": {
      "name": "Prevent Input Delay",
      "command_topic": "tv/command/lgs/inputOptimization",
      "state_topic": "tv/telemetry",
      "icon": "mdi:timer-outline",
      "options": [
        "Standard",
        "Boost"
      ],
      "command_template": "{{ {\"Standard\":\"auto\",\"Boost\":\"on\"}.get(value, value) }}",
      "value_template": "{{ {\"auto\":\"Standard\",\"on\":\"Boost\"}.get((value_json.get('lgs') or {}).get(\"inputOptimization\"), \"None\") }}",
      "unique_id": "lg_tv_prevent_input_delay",
      "default_entity_id": "select.lg_tv_prevent_input_delay",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "allm_setting",
    "conf": {
      "name": "ALLM",
      "command_topic": "tv/command/lgs/enableALLM",
      "state_topic": "tv/telemetry",
      "icon": "mdi:gamepad-square",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"enableALLM\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_allm_setting",
      "default_entity_id": "switch.lg_tv_allm_setting",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "digital_sound_output",
    "conf": {
      "name": "Digital Sound Output",
      "command_topic": "tv/command/lgs/soundOutputDigital",
      "state_topic": "tv/telemetry",
      "icon": "mdi:surround-sound",
      "enabled_by_default": false,
      "entity_category": "config",
      "options": [
        "Auto",
        "PCM",
        "Pass Through"
      ],
      "command_template": "{{ {\"Auto\":\"auto\",\"PCM\":\"pcm\",\"Pass Through\":\"passThrough\"}.get(value, value) }}",
      "value_template": "{{ {\"auto\":\"Auto\",\"pcm\":\"PCM\",\"passThrough\":\"Pass Through\"}.get((value_json.get('lgs') or {}).get(\"soundOutputDigital\"), \"None\") }}",
      "unique_id": "lg_tv_digital_sound_output",
      "default_entity_id": "select.lg_tv_digital_sound_output",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "number",
    "id": "balance",
    "conf": {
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
      "mode": "slider",
      "unique_id": "lg_tv_balance",
      "default_entity_id": "number.lg_tv_balance",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "automatic_volume",
    "conf": {
      "name": "Automatic Volume",
      "command_topic": "tv/command/lgs/autoVolume",
      "state_topic": "tv/telemetry",
      "icon": "mdi:volume-equal",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"autoVolume\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_automatic_volume",
      "default_entity_id": "switch.lg_tv_automatic_volume",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "earc",
    "conf": {
      "name": "eARC",
      "command_topic": "tv/command/lgs/eArcSupport",
      "state_topic": "tv/telemetry",
      "icon": "mdi:audio-input-rca",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"eArcSupport\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_earc",
      "default_entity_id": "switch.lg_tv_earc",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "ip_control",
    "conf": {
      "name": "IP Control",
      "command_topic": "tv/command/lgs/ipControl",
      "state_topic": "tv/telemetry",
      "icon": "mdi:lan",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"ipControl\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_ip_control",
      "default_entity_id": "switch.lg_tv_ip_control",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "vrr_gsync",
    "conf": {
      "name": "VRR & G-Sync",
      "command_topic": "tv/command/lgs/gameOptimization",
      "state_topic": "tv/telemetry",
      "icon": "mdi:sync",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"gameOptimization\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_vrr_gsync",
      "default_entity_id": "switch.lg_tv_vrr_gsync",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "freesync_premium",
    "conf": {
      "name": "AMD FreeSync Premium",
      "command_topic": "tv/command/lgs/freesync",
      "state_topic": "tv/telemetry",
      "icon": "mdi:sync",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"freesync\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_freesync_premium",
      "default_entity_id": "switch.lg_tv_freesync_premium",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "select",
    "id": "dark_room_mode",
    "conf": {
      "name": "Dark Room Mode",
      "command_topic": "tv/command/lgs/darkMode",
      "state_topic": "tv/telemetry",
      "icon": "mdi:weather-night",
      "enabled_by_default": false,
      "entity_category": "config",
      "options": [
        "Off",
        "Level 1",
        "Level 2"
      ],
      "command_template": "{{ {\"Off\":\"off\",\"Level 1\":\"level1\",\"Level 2\":\"level2\"}.get(value, value) }}",
      "value_template": "{{ {\"off\":\"Off\",\"level1\":\"Level 1\",\"level2\":\"Level 2\"}.get((value_json.get('lgs') or {}).get(\"darkMode\"), \"None\") }}",
      "unique_id": "lg_tv_dark_room_mode",
      "default_entity_id": "select.lg_tv_dark_room_mode",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "number",
    "id": "black_stabilizer",
    "conf": {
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
      "mode": "slider",
      "unique_id": "lg_tv_black_stabilizer",
      "default_entity_id": "number.lg_tv_black_stabilizer",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "number",
    "id": "white_stabilizer",
    "conf": {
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
      "mode": "slider",
      "unique_id": "lg_tv_white_stabilizer",
      "default_entity_id": "number.lg_tv_white_stabilizer",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "ai_game_sound",
    "conf": {
      "name": "AI Game Sound",
      "command_topic": "tv/command/lgs/aigamesound",
      "state_topic": "tv/telemetry",
      "icon": "mdi:speaker-wireless",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aigamesound\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_ai_game_sound",
      "default_entity_id": "switch.lg_tv_ai_game_sound",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "screen_saver_ads",
    "conf": {
      "name": "Screen Saver Ads",
      "command_topic": "tv/command/lgs/screenSaverAd",
      "state_topic": "tv/telemetry",
      "icon": "mdi:advertisements",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"screenSaverAd\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_screen_saver_ads",
      "default_entity_id": "switch.lg_tv_screen_saver_ads",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "home_sponsored_tiles",
    "conf": {
      "name": "Sponsored Tiles on Home",
      "command_topic": "tv/command/lgs/homePromotion",
      "state_topic": "tv/telemetry",
      "icon": "mdi:advertisements",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"homePromotion\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_home_sponsored_tiles",
      "default_entity_id": "switch.lg_tv_home_sponsored_tiles",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "home_recommendations",
    "conf": {
      "name": "Recommendations on Home",
      "command_topic": "tv/command/lgs/contentRecommendation",
      "state_topic": "tv/telemetry",
      "icon": "mdi:advertisements",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"contentRecommendation\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_home_recommendations",
      "default_entity_id": "switch.lg_tv_home_recommendations",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "ads_while_watching",
    "conf": {
      "name": "Ads While Watching",
      "command_topic": "tv/command/lgs/livePromotion",
      "state_topic": "tv/telemetry",
      "icon": "mdi:advertisements",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"livePromotion\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_ads_while_watching",
      "default_entity_id": "switch.lg_tv_ads_while_watching",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "smart_tips",
    "conf": {
      "name": "Smart Tips",
      "command_topic": "tv/command/lgs/aiNudge",
      "state_topic": "tv/telemetry",
      "icon": "mdi:lightbulb-outline",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aiNudge\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_smart_tips",
      "default_entity_id": "switch.lg_tv_smart_tips",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  },
  {
    "type": "switch",
    "id": "smart_tips_in_settings",
    "conf": {
      "name": "Smart Tips in Settings",
      "command_topic": "tv/command/lgs/aiSettingsNudge",
      "state_topic": "tv/telemetry",
      "icon": "mdi:lightbulb-outline",
      "enabled_by_default": false,
      "entity_category": "config",
      "value_template": "{{ \"ON\" if (value_json.get('lgs') or {}).get(\"aiSettingsNudge\") else \"OFF\" }}",
      "payload_on": "ON",
      "payload_off": "OFF",
      "unique_id": "lg_tv_smart_tips_in_settings",
      "default_entity_id": "switch.lg_tv_smart_tips_in_settings",
      "device": {
        "identifiers": [
          "lg_tv"
        ],
        "name": "LG webOS TV",
        "model": "webOS TV",
        "manufacturer": "LG",
        "sw_version": "webOS (cleantv)"
      },
      "availability_topic": "tv/status",
      "availability_template": "{{ 'online' if value in ['online', 'off'] else 'offline' }}",
      "payload_available": "online",
      "payload_not_available": "offline"
    }
  }
])GHJSON");
    return value;
}
}

Json haDiscoveryTemplates() { return templates(); }

} } // namespace cleantv::daemon
