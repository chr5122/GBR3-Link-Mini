"""Generate an isolated GB-Link integration tree for v0.6.0 (triple-mode: FRLG fwd + FRLG rev + RSE cable)."""
import io
import os
import subprocess
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEPS = ROOT / '.local'
if 'NATIVE_DEPS' not in os.environ and not (DEPS / 'src').is_dir():
    DEPS = (ROOT.parent / '.local') if (ROOT.parent / '.local/src').is_dir() else (ROOT.parent / 'gbr3-link-mini/.local')
SRC = Path(os.environ.get('NATIVE_DEPS', DEPS)) / 'src'
GB = SRC / 'gb-link'
BASE = '03a54d191e9a3f390ba65ebc83d2d833fd661608'
IDF = 'fff9895c82d744c7237be8847347bdd1b07c6643'
OUT = ROOT / '.local/generated'
FW = OUT / 'firmware'


def replace(path, before, after):
    code = (FW / path).read_text()
    if code.count(before) != 1:
        raise RuntimeError(f'Unexpected GB-Link source in {path}: {before!r}')
    (FW / path).write_text(code.replace(before, after))


def generate():
    for repo, rev in [(GB, BASE), (SRC / 'esp-idf', IDF)]:
        if subprocess.check_output(['git', '-C', repo, 'rev-parse', 'HEAD'], text=True).strip() != rev:
            raise RuntimeError(f'Expected {repo.name} commit {rev}')
    OUT.mkdir(parents=True, exist_ok=True)
    archive = subprocess.check_output(['git', '-C', GB, 'archive', BASE, 'firmware', 'LICENSE'])
    with tarfile.open(fileobj=io.BytesIO(archive)) as src:
        src.extractall(OUT, filter='data')
    replace('main/CMakeLists.txt', 'SRCS ${BRIDGE_SOURCES}',
            'SRCS native/native_core.c native/native_rev_core.c native/cable_translator.c native/native_cable_core.c native/native_port.c native/rfu_reliable.c ${BRIDGE_SOURCES}')
    replace('main/CMakeLists.txt', 'INCLUDE_DIRS "."', 'INCLUDE_DIRS "." "native"')
    link = FW / 'main/native'
    if not link.is_symlink():
        link.symlink_to(ROOT / 'firmware', target_is_directory=True)
    for unit in ['ldn_probe', 'pia_bridge', 'ldn_control']:
        path = FW / f'common/{unit}.c'
        path.write_text('#include "native_port.h"\n' + path.read_text())
    probe = 'common/ldn_probe.c'
    # Do not allow SDK version/partition errors to erase an existing setup.
    replace(probe, 'ESP_ERROR_CHECK(nvs_flash_erase());\n        error = nvs_flash_init();',
            'ESP_LOGE(TAG, "Link Mini: NVS incompatible; preserving it"); return;')
    # Only the local GBR3 handler receives data. Keep upstream management handling.
    for name in ['promiscuous_rx', 'advertisement_rx']:
        start = f'static void {name}(void *buffer, wifi_promiscuous_pkt_type_t type)\n{{'
        replace(probe, start, start + '\n    if (type == WIFI_PKT_DATA) { native_rx(buffer); return; }')
    replace(probe, '.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};',
            '.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA};')
    replace(probe, 'ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));',
            'native_init();\n    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));')
    # Tune random STA MAC per join so nr_endpoint(s_station_mac) == 0xFFF0 (cable bridge_id 0xFFFF > ndsl_id).
    replace(probe, 'esp_fill_random(s_station_mac, 6); s_station_mac[0] = (s_station_mac[0] & 0xfc) | 2;',
            'esp_fill_random(s_station_mac, 6); s_station_mac[0] = (s_station_mac[0] & 0xfc) | 2; native_tune_sta_mac(s_station_mac);')
    ctl = 'common/ldn_control.c'
    replace(ctl, '    pico_link_start();\n    trade_shim_boot', '    trade_shim_boot')
    replace(ctl, 'if (n > 0) s_console_us = esp_timer_get_time();',
            'if (n > 0) return; /* USB telemetry only */')
    pia = 'common/pia_bridge.c'

    def body(signature, content):
        code = (FW / pia).read_text()
        start = code.index(signature + '\n{') + len(signature)
        end = code.index('\n}', start) + 2
        replace(pia, signature + code[start:end], signature + '\n{\n' + content + '\n}')

    body('static void to_pico(const uint8_t *frame, size_t length)',
         '    if (native_from_switch(frame, length)) ++g.frames_to_gba;\n    else ++g.to_gba_lost;')
    body('static bool adapter_link_live(void)', '    return native_armed();')
    replace(pia, 'static bool searches_reported(void) { return pico_link_gba_search_age_ms() >= 0; }',
            'static bool searches_reported(void) { return false; }')
    body('static bool gba_searching(void)', '    return adapter_link_live();')
    body('static void drain_adapter(void)', '    native_poll(feed_rfu1);')
    replace(pia, '    if (!pico_link_gba_active()) pico_link_set_mode();', '    native_reset();')
    # Always restart in place without rebooting the ESP32-S3.
    replace(pia, 'if (pico_link_port() != PICO_PORT_HOST)', 'if (true)')
    replace(pia, '    pico_link_reset_inbound();', '    /* No physical adapter. */')
    replace(pia, '    cfg->maximum = 6;', '    cfg->maximum = 2;')
    replace(pia, 'static const unsigned kChannels[] = {1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10};',
            'static const unsigned kChannels[] = {11, 1, 6};')
    replace(pia, '    cfg->channel = channel ? channel : kHostChannels[esp_random() % 3];',
            '    cfg->channel = 11; (void)channel; (void)kHostChannels;')
    replace(pia, '    g.state = BR_HOST;', '    g.state = BR_HOST;\n    native_host_ready();')
    replace(pia, '            g.state = BR_AUTH;', '            g.state = BR_AUTH;\n            native_rev_joining();')
    replace(pia, '    g.state = BR_RUN;',
            '    g.state = BR_RUN;\n    native_rev_ready((uint8_t)g.net.channel);')
    # R1 room discovery observation (logs channel/activity/host without touching secrets).
    replace(pia, '    if (g.state == BR_SCAN)\n    {\n        if (union_room || net->communication_id != FIRERED_ID || !gba_wants_room()) return;',
            '''    if (g.state == BR_SCAN)
    {
        if (net->communication_id == FIRERED_ID) {
            uint8_t r1_rec[APP_RECORD];
            bool r1_ok = read_room_record(net->app_data, net->app_data_len, r1_rec);
            uint8_t r1_act = r1_ok ? (uint8_t)(bin_u16(r1_rec + 16) & 0x7fu) : 0u;
            const char *r1_host = "";
            for (int i = 0; i < net->member_count; ++i)
                if (net->members[i].index == 0 && net->members[i].name[0]) r1_host = net->members[i].name;
            native_observe_room((uint8_t)net->channel, (uint8_t)net->member_count,
                                (uint8_t)net->maximum, r1_act, r1_ok, r1_host);
        }
        if (union_room || net->communication_id != FIRERED_ID || !gba_wants_room()) return;''')
    replace(pia, '    case BR_SCAN:\n        drain_adapter();', '''    case BR_SCAN:
        if (native_host_only()) {
            listen_on(11, now);
            drain_adapter();
            return;
        }
        drain_adapter();''')
    replace(pia, 'else if (room_idle()) search_other_channels(now);',
            'else if (false && room_idle()) search_other_channels(now);')
    replace(pia, 'if (g.connecting < 0)', 'if (g.connecting < 0 && native_accepting())')
    # A Switch may disconnect before the DS finishes the game's close procedure.
    replace(pia, 'else if (!any_client() && now - g.gba_beacon_ms > BEACON_TIMEOUT_MS)',
            'else if (!any_client() && !native_draining() && now - g.gba_beacon_ms > BEACON_TIMEOUT_MS)')
    replace(probe, 'void app_main(void)\n{\n    bridge_board_init();', r'''#include "driver/uart.h"
#include "soc/uart_pins.h"
void app_main(void)
{
    bridge_board_init();
#if CONFIG_ESP_CONSOLE_UART_DEFAULT
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_0, U0TXD_GPIO_NUM, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    printf("NATIVE UART ready native-rfu-0.6.0\n");
#endif''')
    replace('sdkconfig.defaults.esp32s3', 'CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y',
            'CONFIG_ESP_CONSOLE_UART_DEFAULT=y')
    replace('sdkconfig.defaults.esp32s3', 'CONFIG_ESP_CONSOLE_SECONDARY_NONE=y',
            'CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y')
    for name in ['post-trade.patch', 'entry-repair.patch']:
        subprocess.run(['patch', '-p1', '-F', '0', '-i', str(ROOT / 'patches' / name)],
                       cwd=FW, check=True, stdin=subprocess.DEVNULL)
    header = FW / 'common/trade_shim.h'
    with header.open('a') as f:
        f.write('\nbool trade_shim_menu_poll(int64_t now, bool pressed);\n')
    with (FW / 'sdkconfig.defaults.esp32s3').open('a') as defaults:
        defaults.write('\nCONFIG_APP_PROJECT_VER_FROM_CONFIG=y\nCONFIG_APP_PROJECT_VER="native-rfu-0.6.0"\n')


if __name__ == '__main__':
    generate()
