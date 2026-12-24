#!/usr/bin/env python3
"""Minimal ONVIF Device/Media/Events + PullPoint test client.
Usage: python onvif_test.py <host> [http_port] [--udp-port N] [--skip-slow]
Works against camera onvifd and the x86 test build (localhost:18080).
"""
import http.client
import socket
import sys
import threading
import time
import urllib.parse

SOAP_NS = "http://www.w3.org/2003/05/soap-envelope"
WSSE_NS = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"

def envelope(body, security=False):
    sec = ""
    if security:
        sec = (
            '<s:Header><wsse:Security xmlns:wsse="%s">'
            '<wsse:UsernameToken><wsse:Username>admin</wsse:Username>'
            '<wsse:Password Type="http://docs.oasis-open.org/wss/2004/01/'
            'oasis-200401-wss-username-token-profile-1.0#PasswordText">admin</wsse:Password>'
            '</wsse:UsernameToken></wsse:Security></s:Header>' % WSSE_NS
        )
    return (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<s:Envelope xmlns:s="%s" '
        'xmlns:tds="http://www.onvif.org/ver10/device/wsdl" '
        'xmlns:trt="http://www.onvif.org/ver10/media/wsdl" '
        'xmlns:tev="http://www.onvif.org/ver10/events/wsdl" '
        'xmlns:tt="http://www.onvif.org/ver10/schema" '
        'xmlns:wsnt="http://docs.oasis-open.org/wsn/b-2" '
        'xmlns:wsa5="http://www.w3.org/2005/08/addressing">'
        '%s<s:Body>%s</s:Body></s:Envelope>' % (SOAP_NS, sec, body)
    )

def post(host, port, body, timeout=15, path="/onvif/device_service"):
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    payload = envelope(body, security=True).encode("utf-8")
    try:
        conn.request("POST", path, payload,
                     {"Content-Type": 'application/soap+xml; charset=utf-8; action="test"'})
        resp = conn.getresponse()
        data = resp.read().decode("utf-8", "replace")
        status = resp.status
    finally:
        conn.close()
    return status, data

def get_req(host, port, path, timeout=5):
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        conn.request("GET", path)
        resp = conn.getresponse()
        return resp.status, resp.read().decode("utf-8", "replace")
    finally:
        conn.close()

def check(name, cond, detail=""):
    print(("PASS " if cond else "FAIL ") + name + ((" :: " + detail) if (detail and not cond) else ""))
    if not cond:
        raise AssertionError(name)

def run(host, port, udp_port, skip_slow=False):
    t0 = time.time()
    st, body = post(host, port, """
      <tds:GetSystemDateAndTime/>""")
    check("GetSystemDateAndTime", st == 200 and "UTCDateTime" in body and "LocalDateTime" in body, body[:200])

    st, body = post(host, port, "<tds:GetCapabilities><tds:Category>All</tds:Category></tds:GetCapabilities>")
    check("GetCapabilities", st == 200 and "WSPullPointSupport>true" in body and "/onvif/media_service" in body and "/onvif/events" in body, body[:400])

    st, body = post(host, port, "<tds:GetServices><tds:IncludeCapability>false</tds:IncludeCapability></tds:GetServices>")
    check("GetServices", st == 200 and "device/wsdl" in body and "media/wsdl" in body and "events/wsdl" in body, body[:400])

    st, body = post(host, port, "<tds:GetServices><tds:IncludeCapability>true</tds:IncludeCapability></tds:GetServices>")
    check("GetServices capabilities", st == 200 and "Capabilities" in body, body[:400])

    st, body = post(host, port, "<tds:GetDeviceInformation/>")
    check("GetDeviceInformation", st == 200 and "Manufacturer" in body and "SerialNumber" in body and "FirmwareVersion" in body, body[:400])

    st, body = post(host, port, "<tds:GetHostname/>")
    check("GetHostname", st == 200 and "HostnameInformation" in body, body[:300])

    st, body = post(host, port, "<trt:GetProfiles/>")
    check("GetProfiles", st == 200 and 'token="profile_main"' in body and 'token="profile_sub"' in body and 'token="VSC_1"' in body and "1280" in body and "640" in body, body[:500])

    st, body = post(host, port, "<trt:GetStreamUri><trt:ProfileToken>profile_main</trt:ProfileToken><trt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></trt:StreamSetup></trt:GetStreamUri>")
    check("GetStreamUri main", st == 200 and ("rtsp://%s:554/vs0" % host) in body, body[:500])

    st, body = post(host, port, "<trt:GetStreamUri><trt:ProfileToken>profile_sub</trt:ProfileToken><trt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></trt:StreamSetup></trt:GetStreamUri>")
    check("GetStreamUri sub", st == 200 and ("rtsp://%s:554/vs1" % host) in body, body[:500])

    st, body = post(host, port, "<trt:GetVideoSources/>")
    check("GetVideoSources", st == 200 and 'token="VS_1"' in body, body[:300])
    st, body = post(host, port, "<trt:GetVideoSourceConfigurations/>")
    check("GetVideoSourceConfigurations", st == 200 and 'token="VSC_1"' in body, body[:300])
    st, body = post(host, port, "<trt:GetVideoEncoderConfigurations/>")
    check("GetVideoEncoderConfigurations", st == 200 and 'token="VEC_main"' in body and 'token="VEC_sub"' in body, body[:400])
    st, body = post(host, port, "<trt:GetVideoEncoderConfigurationOptions><trt:ConfigurationToken>VEC_main</trt:ConfigurationToken></trt:GetVideoEncoderConfigurationOptions>")
    check("GetVideoEncoderConfigurationOptions", st == 200 and "ResolutionsAvailable" in body, body[:300])

    st, body = post(host, port, "<tev:GetEventProperties/>")
    check("GetEventProperties", st == 200 and "CellMotionDetector" in body and "MotionAlarm" in body and "ConcreteSet" in body and "Pull" not in body.split("FixedTopicSet")[0], body[:400])

    st, body = post(host, port, "<tev:GetServiceCapabilities/>", path="/onvif/events")
    check("Events GetServiceCapabilities", st == 200 and "tev:GetServiceCapabilitiesResponse" in body and 'WSPullPointSupport="true"' in body, body[:300])

    st, body = post(host, port, "<trt:GetServiceCapabilities/>", path="/onvif/media_service")
    check("Media GetServiceCapabilities", st == 200 and "trt:GetServiceCapabilitiesResponse" in body and 'RTP_TCP="true"' in body, body[:300])

    st, body = post(host, port, "<tds:GetServiceCapabilities/>", path="/onvif/device_service")
    check("Device GetServiceCapabilities", st == 200 and "tds:GetServiceCapabilitiesResponse" in body and "<tds:Network" in body, body[:300])

    st, body = post(host, port, "<tds:GetScopes/>")
    check("GetScopes", st == 200 and "GetScopesResponse" in body and "onvif://www.onvif.org/type/video_encoder" in body, body[:300])

    st, body = post(host, port, "<tds:GetNetworkInterfaces/>")
    check("GetNetworkInterfaces", st == 200 and "NetworkInterfaces token=" in body and "<tt:IPv4>" in body and "FromDHCP" in body, body[:500])

    st, body = post(host, port, "<tds:GetDNS/>")
    check("GetDNS", st == 200 and "DNSInformation" in body, body[:300])

    st, body = post(host, port, "<tds:GetNTP/>")
    check("GetNTP", st == 200 and "NTPInformation" in body, body[:300])

    st, body = post(host, port, "<tds:GetNetworkDefaultGateway/>")
    check("GetNetworkDefaultGateway", st == 200 and "NetworkGateway" in body, body[:300])

    st, body = post(host, port, "<tds:GetEndpointReference/>")
    check("GetEndpointReference", st == 200 and "GetEndpointReferenceResponse" in body and "<tds:GUID>" in body, body[:300])

    st, body = post(host, port, "<trt:GetCompatibleVideoSourceConfigurations><trt:ProfileToken>profile_main</trt:ProfileToken></trt:GetCompatibleVideoSourceConfigurations>", path="/onvif/media_service")
    check("GetCompatibleVideoSourceConfigurations", st == 200 and 'token="VSC_1"' in body, body[:300])

    st, body = post(host, port, "<trt:GetCompatibleVideoEncoderConfigurations><trt:ProfileToken>profile_sub</trt:ProfileToken></trt:GetCompatibleVideoEncoderConfigurations>", path="/onvif/media_service")
    check("GetCompatibleVideoEncoderConfigurations", st == 200 and 'token="VEC_sub"' in body, body[:300])

    st, body = post(host, port, "<trt:GetAudioSources/>", path="/onvif/media_service")
    check("GetAudioSources empty", st == 200 and "GetAudioSourcesResponse" in body, body[:300])

    st, body = post(host, port, "<tev:CreatePullPointSubscription><tev:InitialTerminationTime>PT3600S</tev:InitialTerminationTime></tev:CreatePullPointSubscription>")
    check("CreatePullPointSubscription", st == 200 and "CreatePullPointSubscriptionResponse" in body and "SubscriptionReference" in body and "/onvif/events" in body and "wsnt:TerminationTime" in body, body[:600])

    t = time.time()
    st, body = post(host, port, "<tev:PullMessages><tev:Timeout>PT2S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=10)
    dt = time.time() - t
    check("PullMessages empty long-poll", st == 200 and "PullMessagesResponse" in body and "NotificationMessage" not in body and "<tev:CurrentTime>" in body and "<tev:TerminationTime>" in body and 1.5 <= dt <= 4.5, "dt=%.2f body=%s" % (dt, body[:500]))

    # Long poll interrupted by a motion event.
    result = {}
    def long_poll():
        try:
            result["status"], result["body"] = post(host, port,
                "<tev:PullMessages><tev:Timeout>PT10S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=15)
            result["dt"] = time.time() - tstart
        except Exception as e:
            result["error"] = repr(e)

    tstart = time.time()
    th = threading.Thread(target=long_poll)
    th.start()
    time.sleep(0.5)
    st, gbody = get_req(host, port, "/test/motion?state=1")
    check("test motion on", st == 200 and "state=1" in gbody, gbody)
    th.join(timeout=12)
    check("PullMessages receives motion=true", "body" in result and result["status"] == 200 and "NotificationMessage" in result["body"] and 'Name="IsMotion" Value="true"' in result["body"] and "<tt:Key/>" in result["body"] and result.get("dt", 99) < 4, str(result)[:800])

    # Pull false transition.
    st, body = get_req(host, port, "/test/motion?state=0")
    check("test motion off", st == 200 and "state=0" in body, body)
    st, body = post(host, port, "<tev:PullMessages><tev:Timeout>PT2S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=10)
    check("PullMessages receives motion=false", st == 200 and 'Name="IsMotion" Value="false"' in body, body[:800])

    # Repeating same state must not queue duplicate events.
    get_req(host, port, "/test/motion?state=0")
    t = time.time()
    st, body = post(host, port, "<tev:PullMessages><tev:Timeout>PT1S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=8)
    check("No duplicate event for repeated state", st == 200 and "NotificationMessage" not in body, body[:500])

    st, body = post(host, port, "<wsnt:Renew><wsnt:TerminationTime>PT1800S</wsnt:TerminationTime></wsnt:Renew>")
    check("Renew", st == 200 and "RenewResponse" in body and "TerminationTime" in body, body[:400])

    if udp_port:
        # RTSP -> onvifd heartbeat format; only works when tested on localhost/x86 test server.
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.sendto(b"MOTION 1 101\n", ("127.0.0.1", udp_port))
            time.sleep(0.2)
            st, body = post(host, port, "<tev:PullMessages><tev:Timeout>PT1S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=6)
            check("UDP MOTION 1 -> event", st == 200 and 'Name="IsMotion" Value="true"' in body, body[:600])
            s.sendto(b"MOTION 0 102\n", ("127.0.0.1", udp_port))
            time.sleep(0.2)
            st, body = post(host, port, "<tev:PullMessages><tev:Timeout>PT1S</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>", timeout=6)
            check("UDP MOTION 0 -> event", st == 200 and 'Name="IsMotion" Value="false"' in body, body[:600])
        finally:
            s.close()

    st, body = post(host, port, "<wsnt:Unsubscribe/>")
    check("Unsubscribe", st == 200 and "UnsubscribeResponse" in body, body[:300])

    st, body = post(host, port, "<tds:UnknownAction/>")
    check("Unknown action -> SOAP fault", st == 500 and "Fault" in body and "ActionNotSupported" in body, str(st) + " " + body[:300])

    st, body = get_req(host, port, "/status")
    check("GET /status", st == 200 and "onvifd ok" in body, body)

    print("ALL TESTS PASSED in %.1fs" % (time.time() - t0))

if __name__ == "__main__":
    args = [a for a in sys.argv[1:]]
    skip_slow = False
    if "--skip-slow" in args:
        skip_slow = True
        args.remove("--skip-slow")
    udp_port = None
    if "--udp-port" in args:
        i = args.index("--udp-port")
        udp_port = int(args[i + 1])
        del args[i:i + 2]
    host = args[0] if args else "192.168.5.144"
    port = int(args[1]) if len(args) > 1 else 80
    try:
        run(host, port, udp_port, skip_slow)
    except AssertionError:
        sys.exit(1)
