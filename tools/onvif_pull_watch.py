#!/usr/bin/env python3
"""Subscribe to ONVIF PullPoint on the camera and print motion notifications.
Usage: onvif_pull_watch.py <host> [http_port] [seconds=60] [poll_timeout=10]
"""
import re
import sys
import time

from onvif_test import post


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else "192.168.5.144"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 80
    duration = float(sys.argv[3]) if len(sys.argv) > 3 else 60.0
    poll_to = int(sys.argv[4]) if len(sys.argv) > 4 else 10
    st, body = post(host, port,
                    "<tev:CreatePullPointSubscription><tev:InitialTerminationTime>PT300S</tev:InitialTerminationTime></tev:CreatePullPointSubscription>",
                    timeout=10, path="/onvif/events")
    print("subscribe:", st, "ok" if st == 200 and "CreatePullPointSubscriptionResponse" in body else "FAIL", flush=True)
    if st != 200:
        return 1
    deadline = time.time() + duration
    while time.time() < deadline:
        try:
            st, body = post(host, port,
                            "<tev:PullMessages><tev:Timeout>PT%dS</tev:Timeout><tev:MessageLimit>10</tev:MessageLimit></tev:PullMessages>" % poll_to,
                            timeout=poll_to + 5, path="/onvif/events")
        except Exception as e:
            print("poll error:", e, flush=True)
            time.sleep(1)
            continue
        if "NotificationMessage" in body:
            motions = re.findall(r'Name="IsMotion" Value="(true|false)"', body)
            states = re.findall(r'Name="State" Value="(true|false)"', body)
            times = re.findall(r"<tt:Message[^>]*UtcTime=\"([^\"]+)\"", body)
            print("EVENT", time.strftime("%H:%M:%S"), "IsMotion=", motions, "State=", states, "UtcTime=", times, flush=True)
    try:
        post(host, port, "<wsnt:Unsubscribe/>", timeout=5, path="/onvif/events")
    except Exception:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
