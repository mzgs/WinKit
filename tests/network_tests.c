#include "network_model.h"
#include "network_service.h"
#include "network_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <yyjson.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_dns_preset_catalog_and_packets(void) {
    size_t count = 0;
    const network_dns_preset *presets = network_dns_presets(&count);
    CHECK(presets != NULL);
    CHECK(count == 8);

    const network_dns_preset *dhcp = network_dns_find_preset("dhcp");
    CHECK(dhcp != NULL && dhcp->is_dhcp);

    const network_dns_preset *cf = network_dns_find_preset("cloudflare");
    CHECK(cf != NULL && !cf->is_dhcp);
    CHECK(strcmp(cf->primary_v4, "1.1.1.1") == 0);
    CHECK(strcmp(cf->secondary_v4, "1.0.0.1") == 0);

    const network_dns_preset *cfm = network_dns_find_preset("cloudflare_malware");
    CHECK(cfm != NULL && strcmp(cfm->primary_v4, "1.1.1.2") == 0);

    const network_dns_preset *cff = network_dns_find_preset("cloudflare_family");
    CHECK(cff != NULL && strcmp(cff->primary_v4, "1.1.1.3") == 0);

    const network_dns_preset *q9 = network_dns_find_preset("quad9");
    CHECK(q9 != NULL && strcmp(q9->primary_v4, "9.9.9.9") == 0 &&
          strcmp(q9->secondary_v4, "149.112.112.112") == 0);

    const network_dns_preset *ggl = network_dns_find_preset("google");
    CHECK(ggl != NULL && strcmp(ggl->primary_v4, "8.8.8.8") == 0 &&
          strcmp(ggl->secondary_v4, "8.8.4.4") == 0);

    const network_dns_preset *ag = network_dns_find_preset("adguard");
    CHECK(ag != NULL && strcmp(ag->primary_v4, "94.140.14.14") == 0 &&
          strcmp(ag->secondary_v4, "94.140.15.15") == 0);

    const network_dns_preset *od = network_dns_find_preset("opendns");
    CHECK(od != NULL && strcmp(od->primary_v4, "208.67.222.222") == 0 &&
          strcmp(od->secondary_v4, "208.67.220.220") == 0);

    /* Preset matching */
    CHECK(network_dns_match_preset("1.1.1.1", "1.0.0.1", false) == cf);
    CHECK(network_dns_match_preset("8.8.8.8", "", false) == ggl);
    CHECK(network_dns_match_preset("192.168.1.1", "", true) == dhcp);
    CHECK(network_dns_match_preset("10.0.0.53", "", false) == NULL);

    /* Every non-DHCP preset must have valid IPv4 & IPv6 addresses */
    for (size_t i = 0; i < count; ++i) {
        if (!presets[i].is_dhcp) {
            CHECK(network_validate_ipv4(presets[i].primary_v4));
            CHECK(network_validate_ipv4(presets[i].secondary_v4));
            CHECK(network_validate_ipv6(presets[i].primary_v6));
            CHECK(network_validate_ipv6(presets[i].secondary_v6));
        }
    }

    /* DNS UDP query packet builder & response validation */
    uint8_t pkt[128];
    size_t qlen = network_build_dns_query(0x1234, "example.com", pkt, sizeof pkt);
    CHECK(qlen == 29);
    CHECK(pkt[0] == 0x12 && pkt[1] == 0x34);
    CHECK(pkt[2] == 0x01 && pkt[5] == 0x01); /* RD=1, QDCOUNT=1 */
    CHECK(pkt[12] == 7 && memcmp(pkt + 13, "example", 7) == 0);
    CHECK(pkt[20] == 3 && memcmp(pkt + 21, "com", 3) == 0);
    CHECK(pkt[24] == 0 && pkt[26] == 1 && pkt[28] == 1);

    /* Query itself has QR=0 so should fail response validation */
    CHECK(!network_validate_dns_response(pkt, qlen, 0x1234));
    pkt[2] |= 0x80; /* Set QR=1 */
    CHECK(network_validate_dns_response(pkt, qlen, 0x1234));
    CHECK(!network_validate_dns_response(pkt, qlen, 0x5678));
    CHECK(!network_validate_dns_response(pkt, 8, 0x1234));
    CHECK(network_build_dns_query(1, "", pkt, sizeof pkt) == 0);
    CHECK(network_build_dns_query(1, "bad..domain", pkt, sizeof pkt) == 0);
}

static void test_ip_and_hostname_validation(void) {
    /* Valid IPv4 */
    CHECK(network_validate_ipv4("0.0.0.0"));
    CHECK(network_validate_ipv4("127.0.0.1"));
    CHECK(network_validate_ipv4("1.1.1.1"));
    CHECK(network_validate_ipv4("255.255.255.255"));
    CHECK(network_validate_ipv4("192.168.100.42"));

    /* Invalid IPv4 */
    CHECK(!network_validate_ipv4(""));
    CHECK(!network_validate_ipv4(NULL));
    CHECK(!network_validate_ipv4("256.0.0.1"));
    CHECK(!network_validate_ipv4("1.2.3"));
    CHECK(!network_validate_ipv4("1.2.3.4.5"));
    CHECK(!network_validate_ipv4("01.2.3.4"));
    CHECK(!network_validate_ipv4("1.2.3.4 "));
    CHECK(!network_validate_ipv4("a.b.c.d"));
    CHECK(!network_validate_ipv4("127.0.0.-1"));

    /* Valid IPv6 */
    CHECK(network_validate_ipv6("::1"));
    CHECK(network_validate_ipv6("::"));
    CHECK(network_validate_ipv6("fe80::1"));
    CHECK(network_validate_ipv6("2001:4860:4860::8888"));
    CHECK(network_validate_ipv6("2606:4700:4700:0000:0000:0000:0000:1111"));
    CHECK(network_validate_ipv6("::ffff:127.0.0.1"));
    CHECK(network_validate_ipv6("fe80::"));

    /* Invalid IPv6 */
    CHECK(!network_validate_ipv6(""));
    CHECK(!network_validate_ipv6(NULL));
    CHECK(!network_validate_ipv6(":"));
    CHECK(!network_validate_ipv6(":::"));
    CHECK(!network_validate_ipv6("2001::8888::1"));
    CHECK(!network_validate_ipv6("1:2:3:4:5:6:7"));
    CHECK(!network_validate_ipv6("1:2:3:4:5:6:7:8:9"));
    CHECK(!network_validate_ipv6("12345::1"));
    CHECK(!network_validate_ipv6("gggg::1"));
    CHECK(!network_validate_ipv6(":1:2:3:4:5:6:7"));
    CHECK(!network_validate_ipv6("1:2:3:4:5:6:7:"));

    /* Combined IP validator */
    CHECK(network_validate_ip("127.0.0.1"));
    CHECK(network_validate_ip("::1"));
    CHECK(!network_validate_ip("localhost"));

    /* Valid hostnames */
    CHECK(network_validate_hostname("localhost"));
    CHECK(network_validate_hostname("example.com"));
    CHECK(network_validate_hostname("sub-domain.my-app1.local"));
    CHECK(network_validate_hostname("a.b.c.d"));

    /* Invalid hostnames */
    CHECK(!network_validate_hostname(""));
    CHECK(!network_validate_hostname(NULL));
    CHECK(!network_validate_hostname("-bad.com"));
    CHECK(!network_validate_hostname("bad-.com"));
    CHECK(!network_validate_hostname(".leading.com"));
    CHECK(!network_validate_hostname("trailing.com."));
    CHECK(!network_validate_hostname("double..dot.com"));
    CHECK(!network_validate_hostname("has space.com"));
    CHECK(!network_validate_hostname("bad#comment.com"));
    CHECK(!network_validate_hostname("http://example.com"));
}

static void test_hosts_roundtrip_and_presets(void) {
    const char *sample =
        "# Copyright (c) 1993-2009 Microsoft Corp.\r\n"
        "#\r\n"
        "# 127.0.0.1 is the local loopback description\r\n"
        "\r\n"
        "#\t127.0.0.1       localhost\r\n"
        "#\t::1             localhost\r\n"
        "127.0.0.1\tdev.local # Dev server\r\n"
        "0.0.0.0\ttracker.example.com\r\n";

    network_hosts_doc doc;
    network_hosts_doc_init(&doc);
    CHECK(network_hosts_parse(sample, &doc));
    CHECK(doc.use_crlf == true);
    CHECK(doc.count == 8);

    /* Comments and prose line must remain RAW */
    CHECK(doc.lines[0].kind == NETWORK_HOSTS_LINE_RAW);
    CHECK(doc.lines[1].kind == NETWORK_HOSTS_LINE_RAW);
    CHECK(doc.lines[2].kind == NETWORK_HOSTS_LINE_RAW);
    CHECK(doc.lines[3].kind == NETWORK_HOSTS_LINE_RAW);

    /* Commented entries */
    CHECK(doc.lines[4].kind == NETWORK_HOSTS_LINE_ENTRY);
    CHECK(!doc.lines[4].enabled);
    CHECK(strcmp(doc.lines[4].ip, "127.0.0.1") == 0);
    CHECK(strcmp(doc.lines[4].hostname, "localhost") == 0);

    CHECK(doc.lines[5].kind == NETWORK_HOSTS_LINE_ENTRY);
    CHECK(!doc.lines[5].enabled);
    CHECK(strcmp(doc.lines[5].ip, "::1") == 0);

    /* Active entries */
    CHECK(doc.lines[6].kind == NETWORK_HOSTS_LINE_ENTRY);
    CHECK(doc.lines[6].enabled);
    CHECK(strcmp(doc.lines[6].hostname, "dev.local") == 0);
    CHECK(strcmp(doc.lines[6].comment, "Dev server") == 0);

    size_t enabled = 0;
    CHECK(network_hosts_count_entries(&doc, &enabled) == 4);
    CHECK(enabled == 2);

    /* Lossless untouched round-trip */
    char *unchanged = network_hosts_serialize(&doc);
    CHECK(unchanged != NULL);
    if (unchanged) {
        CHECK(strcmp(unchanged, sample) == 0);
        free(unchanged);
    }

    /* Toggle entry off and add a new entry */
    CHECK(network_hosts_toggle_entry(&doc, 6, false));
    CHECK(network_hosts_add_entry(&doc, "192.168.1.50", "nas.home", "Home NAS", true));
    CHECK(!network_hosts_add_entry(&doc, "999.1.1.1", "bad.local", "", true));
    CHECK(!network_hosts_add_entry(&doc, "127.0.0.1", "bad host", "", true));

    char *modified = network_hosts_serialize(&doc);
    CHECK(modified != NULL);
    if (modified) {
        CHECK(strstr(modified, "# Copyright (c) 1993-2009 Microsoft Corp.\r\n") != NULL);
        CHECK(strstr(modified, "# 127.0.0.1\tdev.local # Dev server\r\n") != NULL);
        CHECK(strstr(modified, "192.168.1.50\tnas.home # Home NAS\r\n") != NULL);

        /* Re-parse serialized file and confirm round-trip semantics */
        network_hosts_doc doc2;
        network_hosts_doc_init(&doc2);
        CHECK(network_hosts_parse(modified, &doc2));
        size_t en2 = 0;
        CHECK(network_hosts_count_entries(&doc2, &en2) == 5);
        CHECK(en2 == 2); /* tracker.example.com + nas.home */
        CHECK(doc2.lines[6].kind == NETWORK_HOSTS_LINE_ENTRY && !doc2.lines[6].enabled);
        CHECK(strcmp(doc2.lines[8].hostname, "nas.home") == 0 && doc2.lines[8].enabled);
        network_hosts_doc_free(&doc2);
        free(modified);
    }

    /* Preset blocklists: apply, detect, idempotent re-apply, remove */
    size_t pcount = 0;
    const network_hosts_preset *hpresets = network_hosts_presets(&pcount);
    CHECK(hpresets != NULL && pcount >= 2);
    CHECK(!network_hosts_has_preset(&doc, "telemetry"));

    size_t added = network_hosts_apply_preset(&doc, "telemetry");
    CHECK(added > 5);
    CHECK(network_hosts_has_preset(&doc, "telemetry"));
    CHECK(network_hosts_apply_preset(&doc, "telemetry") == 0); /* no duplicates */

    /* Serialize and re-parse to verify preset tag survives round-trip */
    char *with_preset = network_hosts_serialize(&doc);
    CHECK(with_preset != NULL);
    if (with_preset) {
        network_hosts_doc doc3;
        network_hosts_doc_init(&doc3);
        CHECK(network_hosts_parse(with_preset, &doc3));
        CHECK(network_hosts_has_preset(&doc3, "telemetry"));
        size_t removed = network_hosts_remove_preset(&doc3, "telemetry");
        CHECK(removed == added);
        CHECK(!network_hosts_has_preset(&doc3, "telemetry"));
        network_hosts_doc_free(&doc3);
        free(with_preset);
    }

    /* Delete single entry */
    size_t before_del = doc.count;
    CHECK(network_hosts_delete_line(&doc, 7));
    CHECK(doc.count == before_del - 1);

    network_hosts_doc_free(&doc);
}

static void test_wifi_xml_parser(void) {
    const char *xml_plain =
        "<?xml version=\"1.0\"?>\n"
        "<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">\n"
        "  <name>Home &amp; Office 5G</name>\n"
        "  <SSIDConfig>\n"
        "    <SSID>\n"
        "      <name>Home &amp; Office 5G</name>\n"
        "    </SSID>\n"
        "  </SSIDConfig>\n"
        "  <connectionType>ESS</connectionType>\n"
        "  <connectionMode>auto</connectionMode>\n"
        "  <MSM>\n"
        "    <security>\n"
        "      <authEncryption>\n"
        "        <authentication>WPA2PSK</authentication>\n"
        "        <encryption>AES</encryption>\n"
        "      </authEncryption>\n"
        "      <sharedKey>\n"
        "        <keyType>passPhrase</keyType>\n"
        "        <protected>false</protected>\n"
        "        <keyMaterial>S3cr3t&lt;Pass&gt;!</keyMaterial>\n"
        "      </sharedKey>\n"
        "    </security>\n"
        "  </MSM>\n"
        "</WLANProfile>\n";

    network_wifi_profile wp;
    memset(&wp, 0, sizeof wp);
    CHECK(network_parse_wifi_profile_xml(xml_plain, &wp));
    CHECK(strcmp(wp.profile_name, "Home & Office 5G") == 0);
    CHECK(strcmp(wp.ssid, "Home & Office 5G") == 0);
    CHECK(strcmp(wp.connection_mode, "auto") == 0);
    CHECK(strcmp(wp.auth, "WPA2PSK") == 0);
    CHECK(strcmp(wp.cipher, "AES") == 0);
    CHECK(strcmp(network_wifi_auth_label(wp.auth), "WPA2-Personal") == 0);
    CHECK(wp.has_password == true);
    CHECK(wp.key_protected == false);
    CHECK(wp.password_revealed == true);
    CHECK(strcmp(wp.key_material, "S3cr3t<Pass>!") == 0);

    /* Protected (encrypted) keyMaterial must NOT be exposed as plaintext */
    const char *xml_protected =
        "<WLANProfile>"
        "  <name>CorpWiFi</name>"
        "  <SSIDConfig><SSID><hex>436F727057694669</hex></SSID></SSIDConfig>"
        "  <connectionMode>manual</connectionMode>"
        "  <MSM><security>"
        "    <authEncryption><authentication>WPA3SAE</authentication><encryption>AES</encryption></authEncryption>"
        "    <sharedKey><protected>true</protected><keyMaterial>01000000D08C9DDF</keyMaterial></sharedKey>"
        "  </security></MSM>"
        "</WLANProfile>";

    memset(&wp, 0, sizeof wp);
    CHECK(network_parse_wifi_profile_xml(xml_protected, &wp));
    CHECK(strcmp(wp.ssid, "CorpWiFi") == 0);
    CHECK(strcmp(wp.connection_mode, "manual") == 0);
    CHECK(strcmp(network_wifi_auth_label(wp.auth), "WPA3-Personal") == 0);
    CHECK(wp.has_password == true);
    CHECK(wp.key_protected == true);
    CHECK(wp.password_revealed == false);
    CHECK(wp.key_material[0] == '\0');

    /* Open network */
    const char *xml_open =
        "<WLANProfile>"
        "  <name>CoffeeShop</name>"
        "  <SSIDConfig><SSID><name>CoffeeShop</name></SSID></SSIDConfig>"
        "  <MSM><security><authEncryption><authentication>open</authentication><encryption>none</encryption></authEncryption></security></MSM>"
        "</WLANProfile>";
    memset(&wp, 0, sizeof wp);
    CHECK(network_parse_wifi_profile_xml(xml_open, &wp));
    CHECK(strcmp(wp.ssid, "CoffeeShop") == 0);
    CHECK(!wp.has_password);
    CHECK(!network_parse_wifi_profile_xml("<NotWifi/>", &wp));
}

static void test_tcp_states_and_fw_helpers(void) {
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_NONE), "—") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_CLOSED), "CLOSED") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_LISTEN), "LISTEN") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_SYN_SENT), "SYN_SENT") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_SYN_RCVD), "SYN_RCVD") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_ESTABLISHED), "ESTABLISHED") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_FIN_WAIT1), "FIN_WAIT1") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_FIN_WAIT2), "FIN_WAIT2") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_CLOSE_WAIT), "CLOSE_WAIT") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_CLOSING), "CLOSING") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_LAST_ACK), "LAST_ACK") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_TIME_WAIT), "TIME_WAIT") == 0);
    CHECK(strcmp(network_tcp_state_label(NETWORK_TCP_STATE_DELETE_TCB), "DELETE_TCB") == 0);

    CHECK(strcmp(network_proto_label(NETWORK_PROTO_TCP), "TCP") == 0);
    CHECK(strcmp(network_proto_label(NETWORK_PROTO_TCP6), "TCP6") == 0);
    CHECK(strcmp(network_proto_label(NETWORK_PROTO_UDP), "UDP") == 0);
    CHECK(strcmp(network_proto_label(NETWORK_PROTO_UDP6), "UDP6") == 0);

    CHECK(network_is_protected_process(0, "System Idle Process"));
    CHECK(network_is_protected_process(4, "System"));
    CHECK(network_is_protected_process(700, "lsass.exe"));
    CHECK(!network_is_protected_process(12345, "chrome.exe"));

    char ep[80];
    network_format_endpoint("127.0.0.1", 8080, false, ep, sizeof ep);
    CHECK(strcmp(ep, "127.0.0.1:8080") == 0);
    network_format_endpoint("::1", 443, true, ep, sizeof ep);
    CHECK(strcmp(ep, "[::1]:443") == 0);
    network_format_endpoint("*", 0, false, ep, sizeof ep);
    CHECK(strcmp(ep, "*:*") == 0);

    char prof[64];
    network_fw_format_profiles(NETWORK_FW_PROFILE_ALL, prof, sizeof prof);
    CHECK(strcmp(prof, "All") == 0);
    network_fw_format_profiles(NETWORK_FW_PROFILE_PRIVATE | NETWORK_FW_PROFILE_PUBLIC, prof, sizeof prof);
    CHECK(strcmp(prof, "Private, Public") == 0);

    char rname[128];
    network_fw_make_rule_name("C:\\Apps\\Foo\\bar.exe", NETWORK_FW_ACTION_BLOCK,
                              NETWORK_FW_DIR_OUT, rname, sizeof rname);
    CHECK(strcmp(rname, "[WinKit] Block bar.exe (Outbound)") == 0);
    CHECK(network_fw_is_winkit_rule_name(rname));
    CHECK(!network_fw_is_winkit_rule_name("Core Networking"));
}

static void test_ports_model_validation_and_eval(void) {
    char norm[128];

    /* Valid port specs & normalization */
    CHECK(network_validate_port_spec("80", norm, sizeof norm) && strcmp(norm, "80") == 0);
    CHECK(network_validate_port_spec(" 8080 ", norm, sizeof norm) && strcmp(norm, "8080") == 0);
    CHECK(network_validate_port_spec("65535", norm, sizeof norm) && strcmp(norm, "65535") == 0);
    CHECK(network_validate_port_spec("8000-8010", norm, sizeof norm) && strcmp(norm, "8000-8010") == 0);
    CHECK(network_validate_port_spec("8000 - 8010", norm, sizeof norm) && strcmp(norm, "8000-8010") == 0);
    CHECK(network_validate_port_spec("443-443", norm, sizeof norm) && strcmp(norm, "443") == 0);
    CHECK(network_validate_port_spec("80, 443, 8000-8010", norm, sizeof norm) &&
          strcmp(norm, "80,443,8000-8010") == 0);

    /* Invalid port specs */
    CHECK(!network_validate_port_spec(NULL, norm, sizeof norm));
    CHECK(!network_validate_port_spec("", norm, sizeof norm));
    CHECK(!network_validate_port_spec("0", norm, sizeof norm));
    CHECK(!network_validate_port_spec("65536", norm, sizeof norm));
    CHECK(!network_validate_port_spec("999999", norm, sizeof norm));
    CHECK(!network_validate_port_spec("8010-8000", norm, sizeof norm));
    CHECK(!network_validate_port_spec("80,", norm, sizeof norm));
    CHECK(!network_validate_port_spec(",80", norm, sizeof norm));
    CHECK(!network_validate_port_spec("80,,443", norm, sizeof norm));
    CHECK(!network_validate_port_spec("-80", norm, sizeof norm));
    CHECK(!network_validate_port_spec("80-81-82", norm, sizeof norm));
    CHECK(!network_validate_port_spec("*", norm, sizeof norm));
    CHECK(!network_validate_port_spec("RPC", norm, sizeof norm));
    CHECK(!network_validate_port_spec("abc", norm, sizeof norm));

    /* Spec contains & first port */
    CHECK(network_port_spec_contains("80", 80));
    CHECK(!network_port_spec_contains("80", 443));
    CHECK(network_port_spec_contains("80, 443, 8000-8010", 443));
    CHECK(network_port_spec_contains("80, 443, 8000-8010", 8000));
    CHECK(network_port_spec_contains("80, 443, 8000-8010", 8005));
    CHECK(network_port_spec_contains("80, 443, 8000-8010", 8010));
    CHECK(!network_port_spec_contains("80, 443, 8000-8010", 8011));
    CHECK(network_port_spec_contains("RPC, 5353", 5353));
    CHECK(!network_port_spec_contains("*", 80));
    CHECK(!network_port_spec_contains("RPC,", 80));
    CHECK(network_port_spec_first_port("8000-8010,80") == 8000);
    CHECK(network_port_spec_first_port("RPC,") == 0);
    CHECK(network_port_spec_first_port("*") == 0);

    /* Port rule detection */
    network_fw_rule pr_yes = { .local_ports = "8080", .protocol = 6 };
    network_fw_rule pr_range = { .local_ports = "8000-8010", .protocol = 17 };
    network_fw_rule pr_star = { .local_ports = "*", .protocol = 256 };
    network_fw_rule pr_rpc = { .local_ports = "RPC,", .protocol = 6 };
    network_fw_rule pr_empty = { .local_ports = "", .protocol = 6 };
    CHECK(network_fw_is_port_rule(&pr_yes));
    CHECK(network_fw_is_port_rule(&pr_range));
    CHECK(!network_fw_is_port_rule(&pr_star));
    CHECK(!network_fw_is_port_rule(&pr_rpc));
    CHECK(!network_fw_is_port_rule(&pr_empty));

    /* Listening socket detection */
    network_connection c_listen = { .proto = NETWORK_PROTO_TCP, .state = NETWORK_TCP_STATE_LISTEN, .local_port = 80 };
    network_connection c_estab  = { .proto = NETWORK_PROTO_TCP, .state = NETWORK_TCP_STATE_ESTABLISHED, .local_port = 51000 };
    network_connection c_udp    = { .proto = NETWORK_PROTO_UDP, .state = NETWORK_TCP_STATE_NONE, .local_port = 5353 };
    network_connection c_udp0   = { .proto = NETWORK_PROTO_UDP, .state = NETWORK_TCP_STATE_NONE, .local_port = 0 };
    CHECK(network_conn_is_listening_port(&c_listen));
    CHECK(!network_conn_is_listening_port(&c_estab));
    CHECK(network_conn_is_listening_port(&c_udp));
    CHECK(!network_conn_is_listening_port(&c_udp0));

    /* Bind scope classification & service names */
    CHECK(network_port_classify_addr("0.0.0.0") == NETWORK_PORT_SCOPE_ALL);
    CHECK(network_port_classify_addr("::") == NETWORK_PORT_SCOPE_ALL);
    CHECK(network_port_classify_addr("127.0.0.1") == NETWORK_PORT_SCOPE_LOOPBACK);
    CHECK(network_port_classify_addr("127.0.1.5") == NETWORK_PORT_SCOPE_LOOPBACK);
    CHECK(network_port_classify_addr("::1") == NETWORK_PORT_SCOPE_LOOPBACK);
    CHECK(network_port_classify_addr("192.168.1.42") == NETWORK_PORT_SCOPE_SPECIFIC);
    CHECK(strcmp(network_port_service_name(80, false), "HTTP") == 0);
    CHECK(strcmp(network_port_service_name(443, false), "HTTPS") == 0);
    CHECK(strcmp(network_port_service_name(443, true), "QUIC / HTTP3") == 0);
    CHECK(strcmp(network_port_service_name(3389, false), "RDP") == 0);
    CHECK(strcmp(network_port_service_name(5432, false), "PostgreSQL") == 0);
    CHECK(network_port_service_name(54321, false)[0] == '\0');

    /* Port rule naming */
    char prname[128];
    network_fw_make_port_rule_name("8080", 6, NETWORK_FW_ACTION_ALLOW, NETWORK_FW_DIR_IN,
                                   prname, sizeof prname);
    CHECK(strcmp(prname, "[WinKit] Allow Port 8080 (TCP Inbound)") == 0);
    CHECK(network_fw_is_winkit_rule_name(prname));
    network_fw_make_port_rule_name("5000-5010", 17, NETWORK_FW_ACTION_BLOCK, NETWORK_FW_DIR_OUT,
                                   prname, sizeof prname);
    CHECK(strcmp(prname, "[WinKit] Block Port 5000-5010 (UDP Outbound)") == 0);
    CHECK(network_fw_is_winkit_rule_name(prname));

    /* Firewall state evaluation (including Block precedence, protocol & app matching) */
    network_fw_rule_list fw;
    network_fw_rule_list_init(&fw);

    size_t matches = 99;
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_TCP, "node.exe",
                                     "C:\\Program Files\\nodejs\\node.exe", &matches) == NETWORK_PORT_FW_NONE);
    CHECK(matches == 0);

    /* Disabled Allow rule counts as matching rule but state stays NONE */
    network_fw_rule r1 = {
        .name = "[WinKit] Allow Port 8080 (TCP Inbound)",
        .local_ports = "8080",
        .protocol = 6,
        .direction = NETWORK_FW_DIR_IN,
        .action = NETWORK_FW_ACTION_ALLOW,
        .enabled = false,
    };
    network_fw_rule_list_push(&fw, &r1);
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_TCP, "node.exe", "", &matches) == NETWORK_PORT_FW_NONE);
    CHECK(matches == 1);

    /* Outbound Allow rule does not mark Inbound listening port as Allowed */
    network_fw_rule r_out = {
        .name = "Allow Out 8080",
        .local_ports = "8080",
        .protocol = 6,
        .direction = NETWORK_FW_DIR_OUT,
        .action = NETWORK_FW_ACTION_ALLOW,
        .enabled = true,
    };
    network_fw_rule_list_push(&fw, &r_out);
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_TCP, "node.exe", "", &matches) == NETWORK_PORT_FW_NONE);

    /* Enable inbound allow -> ALLOWED for TCP, still NONE for UDP */
    fw.items[0].enabled = true;
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_TCP, "node.exe", "", &matches) == NETWORK_PORT_FW_ALLOWED);
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_UDP, "node.exe", "", &matches) == NETWORK_PORT_FW_NONE);

    /* Add enabled inbound Block rule -> BLOCKED overrides ALLOWED */
    network_fw_rule r_blk = {
        .name = "[WinKit] Block Port 8000-8100 (TCP Inbound)",
        .local_ports = "8000-8100",
        .protocol = 6,
        .direction = NETWORK_FW_DIR_IN,
        .action = NETWORK_FW_ACTION_BLOCK,
        .enabled = true,
    };
    network_fw_rule_list_push(&fw, &r_blk);
    CHECK(network_port_eval_fw_state(&fw, 8080, NETWORK_PROTO_TCP, "node.exe", "", &matches) == NETWORK_PORT_FW_BLOCKED);
    CHECK(matches == 2);

    /* App-scoped built-in Windows rules: SMB (System) & Chrome mDNS (5353) */
    network_fw_rule r_smb = {
        .name = "File and Printer Sharing (SMB-In)",
        .app_path = "System",
        .local_ports = "445",
        .protocol = 6,
        .direction = NETWORK_FW_DIR_IN,
        .action = NETWORK_FW_ACTION_ALLOW,
        .enabled = true,
    };
    network_fw_rule r_mdns = {
        .name = "Google Chrome (mDNS-In)",
        .app_path = "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
        .local_ports = "5353",
        .protocol = 17,
        .direction = NETWORK_FW_DIR_IN,
        .action = NETWORK_FW_ACTION_ALLOW,
        .enabled = true,
    };
    network_fw_rule_list_push(&fw, &r_smb);
    network_fw_rule_list_push(&fw, &r_mdns);
    CHECK(network_port_eval_fw_state(&fw, 445, NETWORK_PROTO_TCP, "System", "", &matches) == NETWORK_PORT_FW_ALLOWED);
    CHECK(network_port_eval_fw_state(&fw, 5353, NETWORK_PROTO_UDP, "chrome.exe",
                                     "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", &matches) == NETWORK_PORT_FW_ALLOWED);
    CHECK(network_port_eval_fw_state(&fw, 5353, NETWORK_PROTO_UDP, "other.exe",
                                     "C:\\Apps\\other.exe", &matches) == NETWORK_PORT_FW_NONE);

    network_fw_rule_list_free(&fw);
}

static void test_json_snapshot_export(void) {
    network_adapter_list adapters;
    network_hosts_doc hosts;
    network_conn_list conns;
    network_wifi_list wifi;
    network_fw_rule_list fw_rules;
    network_adapter_list_init(&adapters);
    network_hosts_doc_init(&hosts);
    network_conn_list_init(&conns);
    network_wifi_list_init(&wifi);
    network_fw_rule_list_init(&fw_rules);

    network_adapter a = {
        .id = "{ADAPTER-1}",
        .friendly_name = "Ethernet",
        .description = "Intel(R) Ethernet Controller",
        .type = NETWORK_ADAPTER_ETHERNET,
        .is_up = true,
        .dhcp_enabled = true,
        .ipv4 = "192.168.1.42",
        .gateway = "192.168.1.1",
        .dns_primary = "1.1.1.1",
        .dns_secondary = "1.0.0.1",
        .dns_all = "1.1.1.1, 1.0.0.1",
    };
    network_adapter_list_push(&adapters, &a);

    network_dns_bench_result bench;
    memset(&bench, 0, sizeof bench);
    bench.has_results = true;
    bench.count = 1;
    bench.fastest_index = 0;
    snprintf(bench.entries[0].preset_id, sizeof bench.entries[0].preset_id, "cloudflare");
    snprintf(bench.entries[0].ip, sizeof bench.entries[0].ip, "1.1.1.1");
    bench.entries[0].tested = true;
    bench.entries[0].reachable = true;
    bench.entries[0].latency_ms = 11.4;
    bench.entries[0].is_fastest = true;

    network_hosts_add_entry(&hosts, "0.0.0.0", "ads.example.com", "WinKit-Preset: ads", true);

    network_connection c = {
        .id = "tcp:1",
        .proto = NETWORK_PROTO_TCP,
        .state = NETWORK_TCP_STATE_ESTABLISHED,
        .local_endpoint = "192.168.1.42:51234",
        .remote_endpoint = "1.1.1.1:443",
        .pid = 4321,
        .process_name = "curl.exe",
        .image_path = "C:\\Windows\\System32\\curl.exe",
    };
    network_conn_list_push(&conns, &c);

    network_wifi_profile w = {
        .id = "{W1}::HomeWiFi",
        .interface_desc = "Intel Wi-Fi 6E",
        .profile_name = "HomeWiFi",
        .ssid = "HomeWiFi",
        .auth = "WPA2PSK",
        .cipher = "AES",
        .connection_mode = "auto",
        .key_material = "DO_NOT_EXPORT_SECRET",
        .has_password = true,
        .password_revealed = true,
    };
    network_wifi_list_push(&wifi, &w);

    network_fw_status fws = {
        .com_available = true,
        .domain_enabled = true,
        .private_enabled = true,
        .public_enabled = true,
        .current_profiles = NETWORK_FW_PROFILE_PRIVATE,
    };
    network_fw_rule fwr = {
        .id = "fw:1",
        .name = "[WinKit] Block test.exe (Outbound)",
        .app_path = "C:\\Apps\\test.exe",
        .direction = NETWORK_FW_DIR_OUT,
        .action = NETWORK_FW_ACTION_BLOCK,
        .profiles_mask = NETWORK_FW_PROFILE_ALL,
        .enabled = true,
        .is_winkit_rule = true,
    };
    network_fw_rule_list_push(&fw_rules, &fwr);

    char *json = network_export_snapshot_json(&adapters, &bench, &hosts, &conns, &wifi, &fws, &fw_rules);
    CHECK(json != NULL);
    if (json) {
        /* Plaintext Wi-Fi key must NEVER be exported in JSON snapshots */
        CHECK(strstr(json, "DO_NOT_EXPORT_SECRET") == NULL);

        yyjson_doc *jdoc = yyjson_read(json, strlen(json), 0);
        CHECK(jdoc != NULL);
        if (jdoc) {
            yyjson_val *root = yyjson_doc_get_root(jdoc);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "adapters")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "dns_benchmark")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "hosts_entries")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "connections")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(root, "wifi_profiles")) == 1);
            yyjson_val *fw_obj = yyjson_obj_get(root, "firewall");
            CHECK(fw_obj != NULL);
            CHECK(yyjson_arr_size(yyjson_obj_get(fw_obj, "rules")) == 1);
            yyjson_doc_free(jdoc);
        }
        free(json);
    }

    network_adapter_list_free(&adapters);
    network_hosts_doc_free(&hosts);
    network_conn_list_free(&conns);
    network_wifi_list_free(&wifi);
    network_fw_rule_list_free(&fw_rules);
}

static void test_live_readonly_service_scan(void) {
    network_service *svc = network_service_create(NULL);
    CHECK(svc != NULL);
    if (!svc) return;

    network_service_request_scan_all(svc);

    network_service_status st;
    memset(&st, 0, sizeof st);
    for (int i = 0; i < 200; ++i) {
        network_service_get_status(svc, &st);
        if (st.adapters_loaded && st.hosts_loaded && st.conns_loaded &&
            st.wifi_loaded && st.fw_loaded && !network_service_is_busy(svc)) {
            break;
        }
        Sleep(50);
    }

    CHECK(st.adapters_loaded);
    CHECK(st.hosts_loaded);
    CHECK(st.conns_loaded);
    CHECK(st.wifi_loaded);
    CHECK(st.fw_loaded);

    network_conn_list conns;
    network_conn_list_init(&conns);
    CHECK(network_service_copy_conns(svc, &conns));
    CHECK(conns.count > 0);
    network_conn_list_free(&conns);

    /* Invalid port specs must be rejected synchronously before queuing */
    CHECK(!network_service_add_port_rule(svc, "", "0", NETWORK_PORT_PROTO_TCP,
                                         NETWORK_FW_ACTION_ALLOW, NETWORK_FW_DIR_MODE_IN,
                                         NETWORK_FW_PROFILE_ALL));
    CHECK(!network_service_add_port_rule(svc, "", "99999", NETWORK_PORT_PROTO_TCP,
                                         NETWORK_FW_ACTION_ALLOW, NETWORK_FW_DIR_MODE_IN,
                                         NETWORK_FW_PROFILE_ALL));
    CHECK(!network_service_add_port_rule(svc, "", "bad-port", NETWORK_PORT_PROTO_UDP,
                                         NETWORK_FW_ACTION_BLOCK, NETWORK_FW_DIR_MODE_IN,
                                         NETWORK_FW_PROFILE_ALL));

    network_service_destroy(svc);
}

static void test_network_page_headless_render(void) {
    network_page_state page;
    network_page_init(&page, true, NULL); /* screenshot_mode = true: no auto-scans */
    CHECK(!network_service_is_busy(page.service));

    /* Seed sample items for every tab */
    network_adapter a = {
        .id = "{ETH-0}",
        .friendly_name = "Ethernet",
        .description = "Intel(R) I225-V",
        .type = NETWORK_ADAPTER_ETHERNET,
        .is_up = true,
        .dhcp_enabled = true,
        .link_speed_bps = 1000000000ULL,
        .mac_address = "AA:BB:CC:DD:EE:FF",
        .ipv4 = "192.168.1.10",
        .gateway = "192.168.1.1",
        .dns_primary = "1.1.1.1",
        .dns_secondary = "1.0.0.1",
        .dns_all = "1.1.1.1, 1.0.0.1",
    };
    network_adapter_list_push(&page.adapters, &a);
    page.status.adapters_loaded = true;

    page.bench.has_results = true;
    page.bench.count = 1;
    page.bench.fastest_index = 0;
    snprintf(page.bench.entries[0].preset_id, sizeof page.bench.entries[0].preset_id, "cloudflare");
    snprintf(page.bench.entries[0].ip, sizeof page.bench.entries[0].ip, "1.1.1.1");
    page.bench.entries[0].tested = true;
    page.bench.entries[0].reachable = true;
    page.bench.entries[0].latency_ms = 12.3;
    page.bench.entries[0].is_fastest = true;

    network_hosts_add_entry(&page.hosts_working, "0.0.0.0", "ads.test.local", "WinKit-Preset: ads", true);
    page.status.hosts_loaded = true;

    network_connection c = {
        .id = "tcp:sample",
        .proto = NETWORK_PROTO_TCP,
        .state = NETWORK_TCP_STATE_ESTABLISHED,
        .local_addr = "192.168.1.10",
        .local_port = 50000,
        .local_endpoint = "192.168.1.10:50000",
        .remote_addr = "93.184.216.34",
        .remote_port = 443,
        .remote_endpoint = "93.184.216.34:443",
        .pid = 8888,
        .process_name = "browser.exe",
        .image_path = "C:\\Program Files\\Browser\\browser.exe",
    };
    network_conn_list_push(&page.conns, &c);
    network_connection c_listen = {
        .id = "tcp:listen:3000",
        .proto = NETWORK_PROTO_TCP,
        .state = NETWORK_TCP_STATE_LISTEN,
        .local_addr = "0.0.0.0",
        .local_port = 3000,
        .local_endpoint = "0.0.0.0:3000",
        .remote_addr = "*",
        .remote_endpoint = "*:*",
        .pid = 4242,
        .process_name = "node.exe",
        .image_path = "C:\\Program Files\\nodejs\\node.exe",
    };
    network_conn_list_push(&page.conns, &c_listen);
    network_connection c_udp = {
        .id = "udp:listen:5353",
        .proto = NETWORK_PROTO_UDP,
        .state = NETWORK_TCP_STATE_NONE,
        .local_addr = "127.0.0.1",
        .local_port = 5353,
        .local_endpoint = "127.0.0.1:5353",
        .remote_addr = "*",
        .remote_endpoint = "*:*",
        .pid = 4,
        .process_name = "System",
        .is_protected = true,
    };
    network_conn_list_push(&page.conns, &c_udp);
    page.status.conns_loaded = true;

    network_wifi_profile w = {
        .id = "{WLAN}::OfficeWiFi",
        .interface_guid = "{WLAN}",
        .interface_desc = "Wi-Fi 6E AX210",
        .profile_name = "OfficeWiFi",
        .ssid = "OfficeWiFi",
        .auth = "WPA2PSK",
        .cipher = "AES",
        .connection_mode = "auto",
        .has_password = true,
    };
    network_wifi_list_push(&page.wifi, &w);
    page.status.wifi_loaded = true;
    page.status.wifi_available = true;
    page.status.wifi_interface_count = 1;

    page.fw_status.com_available = true;
    page.fw_status.domain_enabled = true;
    page.fw_status.private_enabled = true;
    page.fw_status.public_enabled = true;
    page.fw_status.current_profiles = NETWORK_FW_PROFILE_PRIVATE;
    network_fw_rule fwr = {
        .id = "fw:sample",
        .name = "[WinKit] Block browser.exe (Outbound)",
        .raw_name = "[WinKit] Block browser.exe (Outbound)",
        .app_path = "C:\\Program Files\\Browser\\browser.exe",
        .direction = NETWORK_FW_DIR_OUT,
        .action = NETWORK_FW_ACTION_BLOCK,
        .profiles_mask = NETWORK_FW_PROFILE_ALL,
        .enabled = true,
        .is_winkit_rule = true,
    };
    network_fw_rule_list_push(&page.fw_rules, &fwr);
    network_fw_rule fwr_port = {
        .id = "fw:port:3000",
        .name = "[WinKit] Allow Port 3000 (TCP Inbound)",
        .raw_name = "[WinKit] Allow Port 3000 (TCP Inbound)",
        .local_ports = "3000",
        .protocol = 6,
        .direction = NETWORK_FW_DIR_IN,
        .action = NETWORK_FW_ACTION_ALLOW,
        .profiles_mask = NETWORK_FW_PROFILE_ALL,
        .enabled = true,
        .is_winkit_rule = true,
    };
    network_fw_rule_list_push(&page.fw_rules, &fwr_port);
    page.status.fw_loaded = true;

    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .theme = CUI_THEME_DARK });
    CHECK(ui != NULL);
    if (!ui) {
        network_page_shutdown(&page);
        return;
    }

    /* Render every tab in wide and narrow viewports */
    for (int tab = 0; tab < NETWORK_TAB_COUNT; ++tab) {
        page.active_tab = tab;
        cui_set_viewport(ui, 1180.0f, 760.0f, 1.0f);
        cui_begin_frame(ui, 1.0f / 60.0f);
        network_page_draw(&page, ui, NULL, false);
        cui_end_frame(ui);

        cui_set_viewport(ui, 540.0f, 640.0f, 1.0f);
        cui_begin_frame(ui, 1.0f / 60.0f);
        network_page_draw(&page, ui, NULL, true);
        cui_end_frame(ui);
    }

    /* Render Ports tab in Firewall Port Rules sub-view as well */
    page.active_tab = NETWORK_TAB_PORTS;
    page.ports_view_mode = 1;
    cui_set_viewport(ui, 1180.0f, 760.0f, 1.0f);
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.ports_view_mode = 0;

    /* Render inspector sheets */
    cui_set_viewport(ui, 1180.0f, 760.0f, 1.0f);
    page.inspector_open = true;
    page.inspect_kind = NETWORK_INSPECT_CONN;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", c.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = NETWORK_INSPECT_PORT;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", c_listen.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = NETWORK_INSPECT_WIFI;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", w.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = NETWORK_INSPECT_FW_RULE;
    snprintf(page.inspect_id, sizeof page.inspect_id, "%s", fwr.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.inspector_open = false;

    /* Render Add Host & Add Firewall Rule modals */
    page.add_host_open = true;
    snprintf(page.add_host_ip, sizeof page.add_host_ip, "127.0.0.1");
    snprintf(page.add_host_name, sizeof page.add_host_name, "myapp.local");
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.add_host_open = false;

    page.add_fw_open = true;
    snprintf(page.add_fw_app, sizeof page.add_fw_app, "C:\\Apps\\demo.exe");
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.add_fw_open = false;

    /* Render Allow / Block Port modal in both modes */
    page.port_rule_dialog_open = true;
    snprintf(page.port_dialog_ports, sizeof page.port_dialog_ports, "8080");
    page.port_dialog_action = 0;
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.port_dialog_action = 1;
    cui_begin_frame(ui, 1.0f / 60.0f);
    network_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);
    page.port_rule_dialog_open = false;

    cui_destroy(ui);
    network_page_shutdown(&page);
}

int main(void) {
    test_dns_preset_catalog_and_packets();
    test_ip_and_hostname_validation();
    test_hosts_roundtrip_and_presets();
    test_wifi_xml_parser();
    test_tcp_states_and_fw_helpers();
    test_ports_model_validation_and_eval();
    test_json_snapshot_export();
    test_live_readonly_service_scan();
    test_network_page_headless_render();

    if (failures > 0) {
        fprintf(stderr, "network_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All network tests passed.");
    return 0;
}
