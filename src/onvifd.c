/*
 * onvifd.c - lightweight ONVIF Device/Media/Events server for Anyka AK3918.
 *
 * Runs alongside the RTSP server (does NOT touch VI/VENC).  Motion state is
 * received from the RTSP process over loopback UDP:
 *     MOTION <state 0|1> <event_id>
 * Heartbeats repeat the current state/event_id once per second; transitions
 * increment event_id.  ONVIF Events uses PullPoint subscriptions and emits
 * tns1:RuleEngine/CellMotionDetector/Motion (or MotionAlarm, see env).
 *
 * Build: arm-anykav200-linux-uclibcgnueabi-gcc -O2 -std=c99 -D_GNU_SOURCE \
 *        onvifd.c -lpthread -o onvifd
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#define MAX_HTTP_BODY   32768
#define RING_MAX        128

static volatile sig_atomic_t g_stop = 0;
static int g_http_fd = -1;
static int g_udp_fd = -1;
static int g_http_port = 80;
static int g_udp_port = 8555;
static char g_manufacturer[64] = "Anyka";
static char g_model[64] = "AK3918 Local Camera";
static char g_firmware[32] = "1.0.0";
static char g_hardware[32] = "AK3918EV200";
static char g_serial[64] = "AK3918-LOCAL-0001";
static char g_hostname[64] = "anyka-camera";
static char g_hwaddr[32] = "00:00:00:00:00:00";
static int g_event_mode = 0;      /* 0=CellMotion, 1=MotionAlarm, 2=both */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond;
static struct motion_event {
    int state;
    unsigned int id;
    time_t when;
} g_ring[RING_MAX];
static unsigned long long g_ring_head = 0;
static int g_have_state = 0;
static unsigned int g_last_event_id = 0;
static int g_last_state = 0;
static int g_sub_active = 0;
static unsigned long long g_sub_cursor = 0;
static time_t g_sub_term = 0;
static unsigned int g_sub_seq = 0;

/* ------------------------------------------------------------------ */
static void log_msg(const char *fmt, ...)
{
    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    va_list ap;
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(stderr, "%s [onvifd] ", ts);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ---------------------------- string buffer ----------------------- */
struct sbuf {
    char *p;
    size_t len;
    size_t cap;
    int err;
};

static void sb_init(struct sbuf *sb)
{
    sb->cap = 4096;
    sb->len = 0;
    sb->err = 0;
    sb->p = (char *)malloc(sb->cap);
    if (!sb->p) {
        sb->err = 1;
        sb->cap = 0;
        return;
    }
    sb->p[0] = 0;
}

static void sb_free(struct sbuf *sb)
{
    free(sb->p);
    sb->p = NULL;
    sb->len = sb->cap = 0;
}

static int sb_grow(struct sbuf *sb, size_t need)
{
    size_t ncap;
    char *np;
    if (sb->err) return -1;
    if (sb->len + need + 1 <= sb->cap) return 0;
    ncap = sb->cap ? sb->cap : 4096;
    while (ncap < sb->len + need + 1) {
        if (ncap > 1024 * 1024) {
            sb->err = 1;
            return -1;
        }
        ncap *= 2;
    }
    np = (char *)realloc(sb->p, ncap);
    if (!np) {
        sb->err = 1;
        return -1;
    }
    sb->p = np;
    sb->cap = ncap;
    return 0;
}

static void sb_add(struct sbuf *sb, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (sb->err) return;
    va_start(ap, fmt);
    n = vsnprintf(sb->p + sb->len, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    if (n < 0) {
        sb->err = 1;
        return;
    }
    if ((size_t)n >= sb->cap - sb->len) {
        if (sb_grow(sb, (size_t)n + 1) < 0) return;
        va_start(ap, fmt);
        n = vsnprintf(sb->p + sb->len, sb->cap - sb->len, fmt, ap);
        va_end(ap);
        if (n < 0) {
            sb->err = 1;
            return;
        }
    }
    sb->len += (size_t)n;
}

/* ----------------------------- helpers ---------------------------- */
static void fmt_iso8601(time_t t, char *out, size_t n)
{
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static const char *bool_str(int v)
{
    return v ? "true" : "false";
}

static void url_http(char *out, size_t n, const char *host, const char *path)
{
    if (g_http_port == 80)
        snprintf(out, n, "http://%s%s", host, path);
    else
        snprintf(out, n, "http://%s:%d%s", host, g_http_port, path);
}

static int parse_duration_seconds(const char *s, int def)
{
    int val = 0;
    if (!s || !*s) return def;
    if (strncmp(s, "PT", 2) != 0 && strncmp(s, "pt", 2) != 0) return def;
    s += 2;
    if (!isdigit((unsigned char)*s)) return def;
    while (isdigit((unsigned char)*s)) {
        val = val * 10 + (*s - '0');
        s++;
    }
    if (*s == 'M' || *s == 'm') val *= 60;
    return val;
}

/* Find the first element with local name `local` and copy its trimmed text. */
static int xml_get_value(const char *xml, const char *local, char *out, size_t outsz)
{
    const char *p = xml;
    size_t llen = strlen(local);
    if (out && outsz) out[0] = 0;
    while ((p = strchr(p, '<')) != NULL) {
        const char *ns, *colon, *lname, *gt, *cstart, *cend;
        size_t nlen, len;
        p++;
        if (*p == '/' || *p == '?' || *p == '!') {
            p = strchr(p, '>');
            if (!p) break;
            p++;
            continue;
        }
        ns = p;
        while (*ns && !isspace((unsigned char)*ns) && *ns != '>' && *ns != '/') ns++;
        colon = (const char *)memchr(p, ':', (size_t)(ns - p));
        lname = colon ? colon + 1 : p;
        nlen = (size_t)(ns - lname);
        if (nlen == llen && strncmp(lname, local, llen) == 0) {
            gt = strchr(ns, '>');
            if (!gt) break;
            if (gt > p && gt[-1] == '/') return 1;
            cstart = gt + 1;
            cend = strchr(cstart, '<');
            if (!cend) cend = cstart + strlen(cstart);
            len = (size_t)(cend - cstart);
            while (len > 0 && isspace((unsigned char)*cstart)) { cstart++; len--; }
            while (len > 0 && isspace((unsigned char)cstart[len - 1])) len--;
            if (out && outsz) {
                if (len >= outsz) len = outsz - 1;
                memcpy(out, cstart, len);
                out[len] = 0;
            }
            return 1;
        }
        p = ns;
    }
    return 0;
}

/* First child element local name inside SOAP Body. */
static void xml_body_action(const char *body, char *out, size_t outsz)
{
    const char *p = body;
    out[0] = 0;
    while ((p = strchr(p, '<')) != NULL) {
        const char *ns, *colon, *ln, *gt;
        size_t nl;
        p++;
        if (*p == '/' || *p == '?' || *p == '!') {
            p = strchr(p, '>');
            if (!p) return;
            p++;
            continue;
        }
        ns = p;
        while (*ns && !isspace((unsigned char)*ns) && *ns != '>' && *ns != '/') ns++;
        colon = (const char *)memchr(p, ':', (size_t)(ns - p));
        ln = colon ? colon + 1 : p;
        nl = (size_t)(ns - ln);
        gt = strchr(ns, '>');
        if (!gt) return;
        if (nl == 4 && strncasecmp(ln, "Body", 4) == 0) {
            const char *q = gt + 1;
            while ((q = strchr(q, '<')) != NULL) {
                const char *ns2, *colon2, *ln2;
                size_t n2;
                q++;
                if (*q == '/' || *q == '?' || *q == '!') {
                    q = strchr(q, '>');
                    if (!q) return;
                    q++;
                    continue;
                }
                ns2 = q;
                while (*ns2 && !isspace((unsigned char)*ns2) && *ns2 != '>' && *ns2 != '/') ns2++;
                colon2 = (const char *)memchr(q, ':', (size_t)(ns2 - q));
                ln2 = colon2 ? colon2 + 1 : q;
                n2 = (size_t)(ns2 - ln2);
                if (n2 >= outsz) n2 = outsz - 1;
                memcpy(out, ln2, n2);
                out[n2] = 0;
                return;
            }
            return;
        }
        p = gt + 1;
    }
}

static void sanitize_host(const char *in, char *out, size_t outsz)
{
    size_t i = 0;
    if (!out || outsz == 0) return;
    out[0] = 0;
    if (!in) return;
    while (*in && isspace((unsigned char)*in)) in++;
    while (*in && i + 1 < outsz) {
        unsigned char c = (unsigned char)*in;
        if (c == ':') break; /* strip :port, IPv4/hostname only */
        if (isalnum(c) || c == '.' || c == '-' || c == '_') {
            out[i++] = (char)c;
        } else {
            break;
        }
        in++;
    }
    out[i] = 0;
    if (!out[0] || strcmp(out, ".") == 0) snprintf(out, outsz, "127.0.0.1");
}

/* ------------------------- motion event queue --------------------- */
static void append_event_locked(int state)
{
    struct motion_event *e = &g_ring[g_ring_head % RING_MAX];
    e->state = state ? 1 : 0;
    e->id = g_last_event_id;
    e->when = time(NULL);
    g_ring_head++;
    pthread_cond_broadcast(&g_cond);
}

static void motion_process(unsigned int id, int state, const char *source)
{
    int changed = 0;
    state = state ? 1 : 0;
    pthread_mutex_lock(&g_lock);
    if (!g_have_state) {
        g_have_state = 1;
        g_last_event_id = id;
        g_last_state = state;
        log_msg("baseline from %s: state=%d id=%u", source, state, id);
        if (state) {
            append_event_locked(1);
            changed = 1;
        }
    } else {
        if (state != g_last_state) {
            g_last_state = state;
            append_event_locked(state);
            changed = 1;
            log_msg("motion=%d from %s id=%u (queued)", state, source, id);
        }
        g_last_event_id = id;
    }
    pthread_mutex_unlock(&g_lock);
    (void)changed;
}

static void motion_test_set(int state)
{
    unsigned int id;
    pthread_mutex_lock(&g_lock);
    id = g_last_event_id + 1;
    g_last_event_id = id;
    pthread_mutex_unlock(&g_lock);
    motion_process(id, state, "test");
}

/* -------------------------- XML responses ------------------------- */
static void xml_begin(struct sbuf *sb)
{
    sb_add(sb,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\" "
        "xmlns:trt=\"http://www.onvif.org/ver10/media/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\" "
        "xmlns:tev=\"http://www.onvif.org/ver10/events/wsdl\" "
        "xmlns:ter=\"http://www.onvif.org/ver10/error\" "
        "xmlns:tns1=\"http://www.onvif.org/ver10/topics\" "
        "xmlns:wsnt=\"http://docs.oasis-open.org/wsn/b-2\" "
        "xmlns:wsa5=\"http://www.w3.org/2005/08/addressing\" "
        "xmlns:wstop=\"http://docs.oasis-open.org/wsn/t-1/TopicSet\" "
        "xmlns:wsrf-r=\"http://docs.oasis-open.org/wsrf/r-2\">\n"
        "<s:Body>\n");
}

static void xml_end(struct sbuf *sb)
{
    sb_add(sb, "</s:Body>\n</s:Envelope>\n");
}

static void soap_fault(struct sbuf *sb, const char *subcode, const char *reason)
{
    xml_begin(sb);
    sb_add(sb,
        "<s:Fault><s:Code><s:Value>s:Receiver</s:Value>"
        "<s:Subcode><s:Value>ter:%s</s:Value></s:Subcode></s:Code>"
        "<s:Reason><s:Text xml:lang=\"en\">%s</s:Text></s:Reason>"
        "</s:Fault>\n", subcode, reason);
    xml_end(sb);
}

static void append_device_capabilities(struct sbuf *sb, const char *host)
{
    char url[256];
    url_http(url, sizeof(url), host, "/onvif/device_service");
    sb_add(sb,
        "<tt:Device><tt:XAddr>%s</tt:XAddr>"
        "<tt:System><tt:DiscoveryResolve>false</tt:DiscoveryResolve>"
        "<tt:DiscoveryBye>false</tt:DiscoveryBye>"
        "<tt:RemoteDiscovery>false</tt:RemoteDiscovery>"
        "<tt:SystemBackup>false</tt:SystemBackup>"
        "<tt:SystemLogging>false</tt:SystemLogging>"
        "<tt:FirmwareUpgrade>false</tt:FirmwareUpgrade>"
        "<tt:SupportedVersions><tt:Major>2</tt:Major><tt:Minor>1</tt:Minor></tt:SupportedVersions>"
        "</tt:System>"
        "<tt:IO><tt:InputConnectors>0</tt:InputConnectors>"
        "<tt:RelayOutputs>0</tt:RelayOutputs></tt:IO>"
        "<tt:Security><tt:TLS1.1>false</tt:TLS1.1><tt:TLS1.2>false</tt:TLS1.2>"
        "<tt:OnboardKeyGeneration>false</tt:OnboardKeyGeneration>"
        "<tt:AccessPolicyConfig>false</tt:AccessPolicyConfig>"
        "<tt:DefaultAccessPolicy>false</tt:DefaultAccessPolicy>"
        "<tt:Dot1X>false</tt:Dot1X>"
        "<tt:RemoteUserHandling>false</tt:RemoteUserHandling>"
        "<tt:X.509Token>false</tt:X.509Token>"
        "<tt:SAMLToken>false</tt:SAMLToken>"
        "<tt:KerberosToken>false</tt:KerberosToken>"
        "<tt:UsernameToken>false</tt:UsernameToken>"
        "<tt:HttpDigest>false</tt:HttpDigest>"
        "<tt:RELToken>false</tt:RELToken></tt:Security>"
        "</tt:Device>\n", url);
    url_http(url, sizeof(url), host, "/onvif/events");
    sb_add(sb,
        "<tt:Events><tt:XAddr>%s</tt:XAddr>"
        "<tt:WSSubscriptionPolicySupport>true</tt:WSSubscriptionPolicySupport>"
        "<tt:WSPullPointSupport>true</tt:WSPullPointSupport>"
        "<tt:WSPausableSubscriptionManagerInterfaceSupport>false</tt:WSPausableSubscriptionManagerInterfaceSupport>"
        "<tt:MaxNotificationProducers>1</tt:MaxNotificationProducers>"
        "<tt:MaxPullPoints>4</tt:MaxPullPoints>"
        "<tt:PersistentNotificationStorage>false</tt:PersistentNotificationStorage>"
        "</tt:Events>\n", url);
    url_http(url, sizeof(url), host, "/onvif/media_service");
    sb_add(sb,
        "<tt:Media><tt:XAddr>%s</tt:XAddr>"
        "<tt:StreamingCapabilities>"
        "<tt:RTPMulticast>false</tt:RTPMulticast>"
        "<tt:RTP_TCP>true</tt:RTP_TCP>"
        "<tt:RTP_RTSP_TCP>true</tt:RTP_RTSP_TCP>"
        "<tt:NonAggregateControl>false</tt:NonAggregateControl>"
        "</tt:StreamingCapabilities></tt:Media>\n", url);
}

static void append_vsc(struct sbuf *sb, const char *tag)
{
    sb_add(sb,
        "<%s token=\"VSC_1\" fixed=\"true\">"
        "<tt:Name>VideoSourceConfig</tt:Name>"
        "<tt:UseCount>2</tt:UseCount>"
        "<tt:SourceToken>VS_1</tt:SourceToken>"
        "<tt:Bounds x=\"0\" y=\"0\" width=\"1280\" height=\"720\"/>"
        "</%s>\n", tag, tag);
}

static void append_venc(struct sbuf *sb, const char *tag, const char *token,
                        const char *name, int w, int h, int fps, int kbps, int gop)
{
    sb_add(sb,
        "<%s token=\"%s\" fixed=\"true\">"
        "<tt:Name>%s</tt:Name>"
        "<tt:UseCount>1</tt:UseCount>"
        "<tt:Encoding>H264</tt:Encoding>"
        "<tt:Resolution><tt:Width>%d</tt:Width><tt:Height>%d</tt:Height></tt:Resolution>"
        "<tt:Quality>5</tt:Quality>"
        "<tt:RateControl><tt:FrameRateLimit>%d</tt:FrameRateLimit>"
        "<tt:EncodingInterval>1</tt:EncodingInterval>"
        "<tt:BitrateLimit>%d</tt:BitrateLimit></tt:RateControl>"
        "<tt:H264><tt:GovLength>%d</tt:GovLength><tt:H264Profile>Main</tt:H264Profile></tt:H264>"
        "<tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type>"
        "<tt:IPv4Address>0.0.0.0</tt:IPv4Address><tt:Port>0</tt:Port></tt:Address>"
        "<tt:TTL>1</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast>"
        "<tt:SessionTimeout>PT60S</tt:SessionTimeout>"
        "</%s>\n", tag, token, name, w, h, fps, kbps, gop, tag);
}

static void append_profile(struct sbuf *sb, const char *token, const char *name,
                           const char *venc_token, const char *venc_name,
                           int w, int h, int fps, int kbps, int gop)
{
    sb_add(sb, "<trt:Profiles token=\"%s\" fixed=\"true\">\n", token);
    sb_add(sb, "<tt:Name>%s</tt:Name>\n", name);
    append_vsc(sb, "tt:VideoSourceConfiguration");
    append_venc(sb, "tt:VideoEncoderConfiguration", venc_token, venc_name,
                w, h, fps, kbps, gop);
    sb_add(sb, "</trt:Profiles>\n");
}

static void append_notification(struct sbuf *sb, int state, time_t when)
{
    char ts[32];
    int emit_cell = (g_event_mode == 0 || g_event_mode == 2);
    int emit_alarm = (g_event_mode == 1 || g_event_mode == 2);
    fmt_iso8601(when, ts, sizeof(ts));
    if (emit_cell) {
        sb_add(sb,
            "<wsnt:NotificationMessage>"
            "<wsnt:Topic Dialect=\"http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet\">"
            "tns1:RuleEngine/CellMotionDetector/Motion</wsnt:Topic>"
            "<wsnt:Message><tt:Message UtcTime=\"%s\" PropertyOperation=\"Changed\">"
            "<tt:Source>"
            "<tt:SimpleItem Name=\"VideoSourceConfigurationToken\" Value=\"VSC_1\"/>"
            "<tt:SimpleItem Name=\"VideoAnalyticsConfigurationToken\" Value=\"VAC_1\"/>"
            "<tt:SimpleItem Name=\"Rule\" Value=\"MyMotionDetectorRule\"/>"
            "</tt:Source>"
            "<tt:Key/>"
            "<tt:Data><tt:SimpleItem Name=\"IsMotion\" Value=\"%s\"/></tt:Data>"
            "</tt:Message></wsnt:Message></wsnt:NotificationMessage>\n",
            ts, bool_str(state));
    }
    if (emit_alarm) {
        sb_add(sb,
            "<wsnt:NotificationMessage>"
            "<wsnt:Topic Dialect=\"http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet\">"
            "tns1:VideoSource/MotionAlarm</wsnt:Topic>"
            "<wsnt:Message><tt:Message UtcTime=\"%s\" PropertyOperation=\"Changed\">"
            "<tt:Source><tt:SimpleItem Name=\"Source\" Value=\"VS_1\"/></tt:Source>"
            "<tt:Key/>"
            "<tt:Data><tt:SimpleItem Name=\"State\" Value=\"%s\"/></tt:Data>"
            "</tt:Message></wsnt:Message></wsnt:NotificationMessage>\n",
            ts, bool_str(state));
    }
}

/* -------------------------- SOAP dispatch ------------------------- */
static void handle_get_system_date_and_time(struct sbuf *sb)
{
    time_t now = time(NULL);
    struct tm utc, loc;
    gmtime_r(&now, &utc);
    localtime_r(&now, &loc);
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime>"
        "<tt:DateTimeType>NTP</tt:DateTimeType>"
        "<tt:DaylightSavings>false</tt:DaylightSavings>"
        "<tt:TimeZone><tt:TZ>UTC</tt:TZ></tt:TimeZone>"
        "<tt:UTCDateTime><tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time>"
        "<tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date></tt:UTCDateTime>"
        "<tt:LocalDateTime><tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time>"
        "<tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date></tt:LocalDateTime>"
        "</tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse>\n",
        utc.tm_hour, utc.tm_min, utc.tm_sec,
        utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
        loc.tm_hour, loc.tm_min, loc.tm_sec,
        loc.tm_year + 1900, loc.tm_mon + 1, loc.tm_mday);
    xml_end(sb);
}

static void handle_get_capabilities(struct sbuf *sb, const char *host)
{
    xml_begin(sb);
    sb_add(sb, "<tds:GetCapabilitiesResponse><tds:Capabilities>\n");
    append_device_capabilities(sb, host);
    sb_add(sb, "</tds:Capabilities></tds:GetCapabilitiesResponse>\n");
    xml_end(sb);
}

static void handle_get_services(struct sbuf *sb, const char *body, const char *host)
{
    char val[32];
    int include_caps = 0;
    char url[256];
    if (xml_get_value(body, "IncludeCapability", val, sizeof(val)) &&
        strcasecmp(val, "true") == 0)
        include_caps = 1;

    xml_begin(sb);
    sb_add(sb, "<tds:GetServicesResponse>\n");
    url_http(url, sizeof(url), host, "/onvif/device_service");
    sb_add(sb,
        "<tds:Service><tds:Namespace>http://www.onvif.org/ver10/device/wsdl</tds:Namespace>"
        "<tds:XAddr>%s</tds:XAddr>", url);
    if (include_caps) sb_add(sb, "<tds:Capabilities/>");
    sb_add(sb, "<tds:Version><tt:Major>2</tt:Major><tt:Minor>1</tt:Minor></tds:Version></tds:Service>\n");

    url_http(url, sizeof(url), host, "/onvif/media_service");
    sb_add(sb,
        "<tds:Service><tds:Namespace>http://www.onvif.org/ver10/media/wsdl</tds:Namespace>"
        "<tds:XAddr>%s</tds:XAddr>", url);
    if (include_caps) sb_add(sb, "<tds:Capabilities/>");
    sb_add(sb, "<tds:Version><tt:Major>2</tt:Major><tt:Minor>1</tt:Minor></tds:Version></tds:Service>\n");

    url_http(url, sizeof(url), host, "/onvif/events");
    sb_add(sb,
        "<tds:Service><tds:Namespace>http://www.onvif.org/ver10/events/wsdl</tds:Namespace>"
        "<tds:XAddr>%s</tds:XAddr>", url);
    if (include_caps) sb_add(sb, "<tds:Capabilities/>");
    sb_add(sb, "<tds:Version><tt:Major>2</tt:Major><tt:Minor>1</tt:Minor></tds:Version></tds:Service>\n");
    sb_add(sb, "</tds:GetServicesResponse>\n");
    xml_end(sb);
}

static void handle_get_device_information(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetDeviceInformationResponse>"
        "<tds:Manufacturer>%s</tds:Manufacturer>"
        "<tds:Model>%s</tds:Model>"
        "<tds:FirmwareVersion>%s</tds:FirmwareVersion>"
        "<tds:SerialNumber>%s</tds:SerialNumber>"
        "<tds:HardwareId>%s</tds:HardwareId>"
        "</tds:GetDeviceInformationResponse>\n",
        g_manufacturer, g_model, g_firmware, g_serial, g_hardware);
    xml_end(sb);
}

static void handle_get_hostname(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetHostnameResponse><tds:HostnameInformation>"
        "<tt:FromDHCP>true</tt:FromDHCP><tt:Name>%s</tt:Name>"
        "</tds:HostnameInformation></tds:GetHostnameResponse>\n", g_hostname);
    xml_end(sb);
}

static int get_iface_ipv4(const char *ifname, char *out, size_t outsz)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq ifr;
    struct sockaddr_in *sin;
    if (fd < 0) return -1;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(fd, SIOCGIFADDR, &ifr) < 0) {
        close(fd);
        return -1;
    }
    sin = (struct sockaddr_in *)&ifr.ifr_addr;
    if (!inet_ntop(AF_INET, &sin->sin_addr, out, (socklen_t)outsz)) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static void handle_get_service_capabilities_device(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetServiceCapabilitiesResponse><tds:Capabilities>"
        "<tds:Network IPFilter=\"false\" ZeroConfiguration=\"false\" "
        "IPVersion6=\"false\" DynDNS=\"false\" Dot11Configuration=\"false\" "
        "HostnameFromDHCP=\"true\" NTP=\"0\" DHCPv6=\"false\"/>"
        "<tds:Security TLS1.0=\"false\" TLS1.1=\"false\" TLS1.2=\"false\" "
        "OnboardKeyGeneration=\"false\" AccessPolicyConfig=\"false\" "
        "DefaultAccessPolicy=\"false\" Dot1X=\"false\" RemoteUserHandling=\"false\" "
        "X.509Token=\"false\" SAMLToken=\"false\" KerberosToken=\"false\" "
        "UsernameToken=\"false\" HttpDigest=\"false\" RELToken=\"false\"/>"
        "<tds:System DiscoveryResolve=\"false\" DiscoveryBye=\"false\" "
        "RemoteDiscovery=\"false\" SystemBackup=\"false\" SystemLogging=\"false\" "
        "FirmwareUpgrade=\"false\"/>"
        "<tds:Misc AuxiliaryCommands=\"\"/>"
        "</tds:Capabilities></tds:GetServiceCapabilitiesResponse>\n");
    xml_end(sb);
}

static void handle_get_scopes(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetScopesResponse>"
        "<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef>"
        "<tt:ScopeItem>onvif://www.onvif.org/type/video_encoder</tt:ScopeItem></tds:Scopes>"
        "<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef>"
        "<tt:ScopeItem>onvif://www.onvif.org/type/Network_Video_Transmitter</tt:ScopeItem></tds:Scopes>"
        "<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef>"
        "<tt:ScopeItem>onvif://www.onvif.org/hardware/AK3918EV200</tt:ScopeItem></tds:Scopes>"
        "<tds:Scopes><tt:ScopeDef>Configurable</tt:ScopeDef>"
        "<tt:ScopeItem>onvif://www.onvif.org/name/%s</tt:ScopeItem></tds:Scopes>"
        "</tds:GetScopesResponse>\n", g_model);
    xml_end(sb);
}

static void handle_get_endpoint_reference(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetEndpointReferenceResponse>"
        "<tds:GUID>urn:uuid:anyka-ak3918-%s</tds:GUID>"
        "</tds:GetEndpointReferenceResponse>\n", g_serial);
    xml_end(sb);
}

static void handle_get_network_interfaces(struct sbuf *sb)
{
    char ip[64] = "0.0.0.0";
    const char *ifname = "wlan0";
    char ifpath[128];

    if (get_iface_ipv4("wlan0", ip, sizeof(ip)) != 0) {
        if (get_iface_ipv4("eth0", ip, sizeof(ip)) == 0)
            ifname = "eth0";
    }
    snprintf(ifpath, sizeof(ifpath), "/sys/class/net/%s/address", ifname);
    {
        FILE *f = fopen(ifpath, "r");
        if (f) {
            char mac[40] = "";
            if (fgets(mac, sizeof(mac), f)) {
                char *p = mac;
                size_t k = 0;
                while (*p && !isspace((unsigned char)*p) && k + 1 < sizeof(mac))
                    mac[k++] = *p++;
                mac[k] = 0;
                if (k >= 11) snprintf(g_hwaddr, sizeof(g_hwaddr), "%s", mac);
            }
            fclose(f);
        }
    }
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetNetworkInterfacesResponse>"
        "<tds:NetworkInterfaces token=\"%s\">"
        "<tt:Enabled>true</tt:Enabled>"
        "<tt:Info><tt:Name>%s</tt:Name><tt:HwAddress>%s</tt:HwAddress>"
        "<tt:MTU>1500</tt:MTU></tt:Info>"
        "<tt:Link>"
        "<tt:AdminSettings><tt:AutoNegotiation>true</tt:AutoNegotiation>"
        "<tt:Speed>100</tt:Speed><tt:Duplex>Full</tt:Duplex></tt:AdminSettings>"
        "<tt:OperSettings><tt:AutoNegotiation>true</tt:AutoNegotiation>"
        "<tt:Speed>100</tt:Speed><tt:Duplex>Full</tt:Duplex></tt:OperSettings>"
        "<tt:InterfaceType>71</tt:InterfaceType>"
        "</tt:Link>"
        "<tt:IPv4><tt:Enabled>true</tt:Enabled><tt:Config>"
        "<tt:FromDHCP><tt:Address>%s</tt:Address><tt:PrefixLength>24</tt:PrefixLength></tt:FromDHCP>"
        "<tt:DHCP>true</tt:DHCP>"
        "</tt:Config></tt:IPv4>"
        "<tt:IPv6><tt:Enabled>false</tt:Enabled></tt:IPv6>"
        "</tds:NetworkInterfaces>"
        "</tds:GetNetworkInterfacesResponse>\n",
        ifname, ifname, g_hwaddr, ip);
    xml_end(sb);
}

static void handle_get_dns(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetDNSResponse><tds:DNSInformation>"
        "<tt:FromDHCP>true</tt:FromDHCP>"
        "</tds:DNSInformation></tds:GetDNSResponse>\n");
    xml_end(sb);
}

static void handle_get_ntp(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetNTPResponse><tds:NTPInformation>"
        "<tt:FromDHCP>false</tt:FromDHCP>"
        "</tds:NTPInformation></tds:GetNTPResponse>\n");
    xml_end(sb);
}

static void handle_get_network_default_gateway(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tds:GetNetworkDefaultGatewayResponse><tds:NetworkGateway>"
        "</tds:NetworkGateway></tds:GetNetworkDefaultGatewayResponse>\n");
    xml_end(sb);
}

static void handle_get_profiles(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb, "<trt:GetProfilesResponse>\n");
    append_profile(sb, "profile_main", "MainStream", "VEC_main", "MainEncoder",
                   1280, 720, 15, 2000, 30);
    append_profile(sb, "profile_sub", "SubStream", "VEC_sub", "SubEncoder",
                   640, 480, 15, 200, 30);
    sb_add(sb, "</trt:GetProfilesResponse>\n");
    xml_end(sb);
}

static void handle_get_video_sources(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<trt:GetVideoSourcesResponse>"
        "<trt:VideoSources token=\"VS_1\">"
        "<tt:Framerate>15</tt:Framerate>"
        "<tt:Resolution><tt:Width>1280</tt:Width><tt:Height>720</tt:Height></tt:Resolution>"
        "</trt:VideoSources>"
        "</trt:GetVideoSourcesResponse>\n");
    xml_end(sb);
}

static void handle_get_video_source_configurations(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb, "<trt:GetVideoSourceConfigurationsResponse>\n");
    append_vsc(sb, "trt:Configurations");
    sb_add(sb, "</trt:GetVideoSourceConfigurationsResponse>\n");
    xml_end(sb);
}

static void handle_get_video_encoder_configurations(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb, "<trt:GetVideoEncoderConfigurationsResponse>\n");
    append_venc(sb, "trt:Configurations", "VEC_main", "MainEncoder",
                1280, 720, 15, 2000, 30);
    append_venc(sb, "trt:Configurations", "VEC_sub", "SubEncoder",
                640, 480, 15, 200, 30);
    sb_add(sb, "</trt:GetVideoEncoderConfigurationsResponse>\n");
    xml_end(sb);
}

static void handle_get_video_encoder_config_options(struct sbuf *sb, const char *body)
{
    char token[64] = "VEC_main";
    xml_get_value(body, "ConfigurationToken", token, sizeof(token));
    xml_begin(sb);
    sb_add(sb, "<trt:GetVideoEncoderConfigurationOptionsResponse><trt:Options>\n");
    sb_add(sb,
        "<tt:QualityRange><tt:Min>1</tt:Min><tt:Max>6</tt:Max></tt:QualityRange>"
        "<tt:H264><tt:ResolutionsAvailable>"
        "<tt:Width>1280</tt:Width><tt:Height>720</tt:Height>"
        "</tt:ResolutionsAvailable><tt:ResolutionsAvailable>"
        "<tt:Width>640</tt:Width><tt:Height>480</tt:Height>"
        "</tt:ResolutionsAvailable>"
        "<tt:GovLengthRange><tt:Min>1</tt:Min><tt:Max>60</tt:Max></tt:GovLengthRange>"
        "<tt:FrameRateRange><tt:Min>1</tt:Min><tt:Max>15</tt:Max></tt:FrameRateRange>"
        "<tt:EncodingIntervalRange><tt:Min>1</tt:Min><tt:Max>1</tt:Max></tt:EncodingIntervalRange>"
        "<tt:H264ProfilesSupported>Main</tt:H264ProfilesSupported>"
        "</tt:H264>\n");
    sb_add(sb, "</trt:Options></trt:GetVideoEncoderConfigurationOptionsResponse>\n");
    xml_end(sb);
    (void)token;
}

static void handle_get_stream_uri(struct sbuf *sb, const char *body, const char *host)
{
    char token[128] = "";
    const char *suffix = "vs0";
    xml_get_value(body, "ProfileToken", token, sizeof(token));
    if (strstr(token, "sub") || strstr(token, "Sub") || strstr(token, "vs1"))
        suffix = "vs1";
    xml_begin(sb);
    sb_add(sb,
        "<trt:GetStreamUriResponse><trt:MediaUri>"
        "<tt:Uri>rtsp://%s:554/%s</tt:Uri>"
        "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect>"
        "<tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
        "<tt:Timeout>PT60S</tt:Timeout>"
        "</trt:MediaUri></trt:GetStreamUriResponse>\n", host, suffix);
    xml_end(sb);
}

static void handle_get_compatible_video_source_configurations(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb, "<trt:GetCompatibleVideoSourceConfigurationsResponse>\n");
    append_vsc(sb, "trt:Configurations");
    sb_add(sb, "</trt:GetCompatibleVideoSourceConfigurationsResponse>\n");
    xml_end(sb);
}

static void handle_get_compatible_video_encoder_configurations(struct sbuf *sb, const char *body)
{
    char token[128] = "";
    int sub = 0;
    xml_get_value(body, "ProfileToken", token, sizeof(token));
    if (strstr(token, "sub") || strstr(token, "Sub") || strstr(token, "vs1"))
        sub = 1;
    xml_begin(sb);
    sb_add(sb, "<trt:GetCompatibleVideoEncoderConfigurationsResponse>\n");
    if (sub)
        append_venc(sb, "trt:Configurations", "VEC_sub", "SubEncoder",
                    640, 480, 15, 200, 30);
    else
        append_venc(sb, "trt:Configurations", "VEC_main", "MainEncoder",
                    1280, 720, 15, 2000, 30);
    sb_add(sb, "</trt:GetCompatibleVideoEncoderConfigurationsResponse>\n");
    xml_end(sb);
}

static void handle_empty_response(struct sbuf *sb, const char *ns, const char *name)
{
    xml_begin(sb);
    sb_add(sb, "<%s:%s/>\n", ns, name);
    xml_end(sb);
}

/* ---------------------------- Events ------------------------------ */
static void handle_get_event_properties(struct sbuf *sb, const char *host)
{
    char url[256];
    url_http(url, sizeof(url), host, "/onvif/events");
    xml_begin(sb);
    sb_add(sb, "<tev:GetEventPropertiesResponse>\n");
    sb_add(sb, "<tev:TopicNamespaceLocation>http://www.onvif.org/onvif/ver10/topics/topicns.xml</tev:TopicNamespaceLocation>\n");
    sb_add(sb, "<wsnt:FixedTopicSet>true</wsnt:FixedTopicSet>\n");
    sb_add(sb,
        "<wstop:TopicSet>"
        "<tns1:RuleEngine>"
        "<tns1:CellMotionDetector>"
        "<tns1:Motion wstop:topic=\"true\">"
        "<tt:MessageDescription IsProperty=\"true\">"
        "<tt:Source>"
        "<tt:SimpleItemDescription Name=\"VideoSourceConfigurationToken\" Type=\"tt:ReferenceToken\"/>"
        "<tt:SimpleItemDescription Name=\"VideoAnalyticsConfigurationToken\" Type=\"tt:ReferenceToken\"/>"
        "<tt:SimpleItemDescription Name=\"Rule\" Type=\"tt:String\"/>"
        "</tt:Source>"
        "<tt:Data><tt:SimpleItemDescription Name=\"IsMotion\" Type=\"tt:boolean\"/></tt:Data>"
        "</tt:MessageDescription>"
        "</tns1:Motion>"
        "</tns1:CellMotionDetector>"
        "</tns1:RuleEngine>\n"
        "<tns1:VideoSource>"
        "<tns1:MotionAlarm wstop:topic=\"true\">"
        "<tt:MessageDescription IsProperty=\"true\">"
        "<tt:Source><tt:SimpleItemDescription Name=\"Source\" Type=\"tt:ReferenceToken\"/></tt:Source>"
        "<tt:Data><tt:SimpleItemDescription Name=\"State\" Type=\"tt:boolean\"/></tt:Data>"
        "</tt:MessageDescription>"
        "</tns1:MotionAlarm>"
        "</tns1:VideoSource>"
        "</wstop:TopicSet>\n");
    sb_add(sb, "<wsnt:TopicExpressionDialect>http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet</wsnt:TopicExpressionDialect>\n");
    sb_add(sb, "<wsnt:TopicExpressionDialect>http://docs.oasis-open.org/wsn/t-1/TopicExpression/Simple</wsnt:TopicExpressionDialect>\n");
    sb_add(sb, "<tev:MessageContentFilterDialect>http://www.onvif.org/ver10/tev/messageContentFilter/ItemFilter</tev:MessageContentFilterDialect>\n");
    sb_add(sb, "<tev:MessageContentSchemaLocation>http://www.onvif.org/onvif/ver10/schema/onvif.xsd</tev:MessageContentSchemaLocation>\n");
    sb_add(sb, "</tev:GetEventPropertiesResponse>\n");
    xml_end(sb);
    (void)url;
}

static void handle_get_service_capabilities_events(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<tev:GetServiceCapabilitiesResponse>"
        "<tev:Capabilities WSSubscriptionPolicySupport=\"true\" "
        "WSPullPointSupport=\"true\" "
        "WSPausableSubscriptionManagerInterfaceSupport=\"false\" "
        "MaxNotificationProducers=\"1\" MaxPullPoints=\"1\" "
        "PersistentNotificationStorage=\"false\"/>"
        "</tev:GetServiceCapabilitiesResponse>\n");
    xml_end(sb);
}

static void handle_get_service_capabilities_media(struct sbuf *sb)
{
    xml_begin(sb);
    sb_add(sb,
        "<trt:GetServiceCapabilitiesResponse>"
        "<trt:Capabilities SnapshotUri=\"false\" Rotation=\"false\" "
        "VideoSourceMode=\"false\" OSD=\"false\" TemporaryOSDText=\"false\" "
        "EXI=\"false\">"
        "<trt:ProfileCapabilities MaximumNumberOfProfiles=\"2\"/>"
        "<trt:StreamingCapabilities RTPMulticast=\"false\" RTP_TCP=\"true\" "
        "RTP_RTSP_TCP=\"true\" NonAggregateControl=\"false\"/>"
        "</trt:Capabilities>"
        "</trt:GetServiceCapabilitiesResponse>\n");
    xml_end(sb);
}

static void handle_create_pullpoint(struct sbuf *sb, const char *body, const char *host)
{
    char tval[64];
    int term = 3600;
    char cur[32], term_s[32], url[256];
    time_t now = time(NULL);
    if (xml_get_value(body, "InitialTerminationTime", tval, sizeof(tval)))
        term = parse_duration_seconds(tval, 3600);
    if (term < 60) term = 60;
    if (term > 86400) term = 86400;
    pthread_mutex_lock(&g_lock);
    g_sub_seq++;
    g_sub_cursor = g_ring_head;
    g_sub_term = now + term;
    g_sub_active = 1;
    pthread_mutex_unlock(&g_lock);
    fmt_iso8601(now, cur, sizeof(cur));
    fmt_iso8601(now + term, term_s, sizeof(term_s));
    url_http(url, sizeof(url), host, "/onvif/events");
    xml_begin(sb);
    sb_add(sb,
        "<tev:CreatePullPointSubscriptionResponse>"
        "<tev:SubscriptionReference>"
        "<wsa5:Address>%s</wsa5:Address>"
        "<wsa5:ReferenceParameters><wsnt:SubscriptionId>sub%u</wsnt:SubscriptionId></wsa5:ReferenceParameters>"
        "</tev:SubscriptionReference>"
        "<wsnt:CurrentTime>%s</wsnt:CurrentTime>"
        "<wsnt:TerminationTime>%s</wsnt:TerminationTime>"
        "</tev:CreatePullPointSubscriptionResponse>\n",
        url, g_sub_seq, cur, term_s);
    xml_end(sb);
    log_msg("PullPoint subscription created id=sub%u term=%ds resources=%llu",
            g_sub_seq, term, g_ring_head);
}

static void handle_pull_messages(struct sbuf *sb, const char *body)
{
    char val[64];
    int timeout = 20;
    int limit = 10;
    int i, n = 0;
    struct motion_event ev[64];
    unsigned long long start_idx;
    time_t term;
    struct timespec deadline;
    char cur[32], term_s[32];
    time_t now;

    if (xml_get_value(body, "Timeout", val, sizeof(val)))
        timeout = parse_duration_seconds(val, 20);
    if (timeout < 0) timeout = 0;
    if (timeout > 65) timeout = 65;
    if (xml_get_value(body, "MessageLimit", val, sizeof(val))) {
        limit = atoi(val);
        if (limit < 1) limit = 1;
        if (limit > 64) limit = 64;
    }

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout;

    pthread_mutex_lock(&g_lock);
    if (!g_sub_active) {
        g_sub_cursor = g_ring_head;
        g_sub_active = 1;
        g_sub_term = time(NULL) + 3600;
    }
    for (;;) {
        if (g_sub_cursor > g_ring_head) g_sub_cursor = g_ring_head;
        if (g_ring_head > RING_MAX && g_sub_cursor < g_ring_head - RING_MAX)
            g_sub_cursor = g_ring_head - RING_MAX;
        if (g_ring_head > g_sub_cursor) break;
        if (timeout == 0) break;
        if (g_stop) break;
        {
            int rc = pthread_cond_timedwait(&g_cond, &g_lock, &deadline);
            if (rc == ETIMEDOUT) break;
        }
    }
    start_idx = g_sub_cursor;
    while (n < limit && start_idx + (unsigned long long)n < g_ring_head) {
        ev[n] = g_ring[(start_idx + (unsigned long long)n) % RING_MAX];
        n++;
    }
    g_sub_cursor = start_idx + (unsigned long long)n;
    term = g_sub_term;
    pthread_mutex_unlock(&g_lock);

    now = time(NULL);
    fmt_iso8601(now, cur, sizeof(cur));
    fmt_iso8601(term, term_s, sizeof(term_s));
    xml_begin(sb);
    sb_add(sb, "<tev:PullMessagesResponse>\n");
    sb_add(sb, "<tev:CurrentTime>%s</tev:CurrentTime>\n", cur);
    sb_add(sb, "<tev:TerminationTime>%s</tev:TerminationTime>\n", term_s);
    for (i = 0; i < n; i++)
        append_notification(sb, ev[i].state, ev[i].when);
    sb_add(sb, "</tev:PullMessagesResponse>\n");
    xml_end(sb);
    if (n > 0)
        log_msg("PullMessages returned %d event(s), cumulative cursor=%llu", n, g_sub_cursor);
}

static void handle_renew(struct sbuf *sb, const char *body)
{
    char val[64];
    int term = 3600;
    time_t now = time(NULL);
    char cur[32], term_s[32];
    if (xml_get_value(body, "TerminationTime", val, sizeof(val)))
        term = parse_duration_seconds(val, 3600);
    if (term < 60) term = 60;
    if (term > 86400) term = 86400;
    pthread_mutex_lock(&g_lock);
    g_sub_term = now + term;
    g_sub_active = 1;
    pthread_mutex_unlock(&g_lock);
    fmt_iso8601(now, cur, sizeof(cur));
    fmt_iso8601(now + term, term_s, sizeof(term_s));
    xml_begin(sb);
    sb_add(sb,
        "<wsnt:RenewResponse>"
        "<wsnt:TerminationTime>%s</wsnt:TerminationTime>"
        "<wsnt:CurrentTime>%s</wsnt:CurrentTime>"
        "</wsnt:RenewResponse>\n", term_s, cur);
    xml_end(sb);
}

static void handle_unsubscribe(struct sbuf *sb)
{
    pthread_mutex_lock(&g_lock);
    g_sub_active = 0;
    g_sub_term = 0;
    pthread_mutex_unlock(&g_lock);
    xml_begin(sb);
    sb_add(sb, "<wsnt:UnsubscribeResponse/>\n");
    xml_end(sb);
}

/* Dispatch one SOAP request; fills `out` with full XML envelope. */
static int handle_soap(const char *path, const char *body, const char *host, struct sbuf *out)
{
    char action[80];
    xml_body_action(body, action, sizeof(action));
    if (!action[0]) {
        soap_fault(out, "InvalidArgVal", "Empty SOAP body");
        return 500;
    }

    if (strcmp(action, "GetSystemDateAndTime") == 0) {
        handle_get_system_date_and_time(out);
    } else if (strcmp(action, "GetCapabilities") == 0) {
        handle_get_capabilities(out, host);
    } else if (strcmp(action, "GetServices") == 0) {
        handle_get_services(out, body, host);
    } else if (strcmp(action, "GetServiceCapabilities") == 0) {
        if (path && strstr(path, "/events"))
            handle_get_service_capabilities_events(out);
        else if (path && strstr(path, "/media"))
            handle_get_service_capabilities_media(out);
        else
            handle_get_service_capabilities_device(out);
    } else if (strcmp(action, "GetDeviceInformation") == 0) {
        handle_get_device_information(out);
    } else if (strcmp(action, "GetHostname") == 0) {
        handle_get_hostname(out);
    } else if (strcmp(action, "GetScopes") == 0) {
        handle_get_scopes(out);
    } else if (strcmp(action, "GetEndpointReference") == 0) {
        handle_get_endpoint_reference(out);
    } else if (strcmp(action, "GetNetworkInterfaces") == 0) {
        handle_get_network_interfaces(out);
    } else if (strcmp(action, "GetDNS") == 0) {
        handle_get_dns(out);
    } else if (strcmp(action, "GetNTP") == 0) {
        handle_get_ntp(out);
    } else if (strcmp(action, "GetNetworkDefaultGateway") == 0) {
        handle_get_network_default_gateway(out);
    } else if (strcmp(action, "GetUsers") == 0) {
        handle_empty_response(out, "tds", "GetUsersResponse");
    } else if (strcmp(action, "GetProfiles") == 0) {
        handle_get_profiles(out);
    } else if (strcmp(action, "GetVideoSources") == 0) {
        handle_get_video_sources(out);
    } else if (strcmp(action, "GetVideoSourceConfigurations") == 0) {
        handle_get_video_source_configurations(out);
    } else if (strcmp(action, "GetVideoEncoderConfigurations") == 0) {
        handle_get_video_encoder_configurations(out);
    } else if (strcmp(action, "GetVideoEncoderConfigurationOptions") == 0) {
        handle_get_video_encoder_config_options(out, body);
    } else if (strcmp(action, "GetCompatibleVideoSourceConfigurations") == 0) {
        handle_get_compatible_video_source_configurations(out);
    } else if (strcmp(action, "GetCompatibleVideoEncoderConfigurations") == 0) {
        handle_get_compatible_video_encoder_configurations(out, body);
    } else if (strcmp(action, "GetStreamUri") == 0) {
        handle_get_stream_uri(out, body, host);
    } else if (strcmp(action, "GetAudioSources") == 0) {
        handle_empty_response(out, "trt", "GetAudioSourcesResponse");
    } else if (strcmp(action, "GetAudioSourceConfigurations") == 0) {
        handle_empty_response(out, "trt", "GetAudioSourceConfigurationsResponse");
    } else if (strcmp(action, "GetAudioEncoderConfigurations") == 0) {
        handle_empty_response(out, "trt", "GetAudioEncoderConfigurationsResponse");
    } else if (strcmp(action, "GetVideoAnalyticsConfigurations") == 0) {
        handle_empty_response(out, "trt", "GetVideoAnalyticsConfigurationsResponse");
    } else if (strcmp(action, "GetMetadataConfigurations") == 0) {
        handle_empty_response(out, "trt", "GetMetadataConfigurationsResponse");
    } else if (strcmp(action, "GetOSDs") == 0) {
        handle_empty_response(out, "trt", "GetOSDsResponse");
    } else if (strcmp(action, "GetEventProperties") == 0) {
        handle_get_event_properties(out, host);
    } else if (strcmp(action, "CreatePullPointSubscription") == 0) {
        handle_create_pullpoint(out, body, host);
    } else if (strcmp(action, "PullMessages") == 0) {
        handle_pull_messages(out, body);
    } else if (strcmp(action, "Renew") == 0) {
        handle_renew(out, body);
    } else if (strcmp(action, "Unsubscribe") == 0) {
        handle_unsubscribe(out);
    } else if (strcmp(action, "SetSynchronizationPoint") == 0) {
        xml_begin(out);
        sb_add(out, "<tev:SetSynchronizationPointResponse/>\n");
        xml_end(out);
    } else {
        char reason[160];
        snprintf(reason, sizeof(reason), "Action not supported: %s", action);
        soap_fault(out, "ActionNotSupported", reason);
        return 500;
    }
    return 200;
}

/* ----------------------------- HTTP ------------------------------- */
static int send_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static void http_reply(int fd, int status, const char *ctype,
                       const char *body, size_t len)
{
    const char *reason;
    char hdr[512];
    int n;
    switch (status) {
    case 200: reason = "OK"; break;
    case 400: reason = "Bad Request"; break;
    case 404: reason = "Not Found"; break;
    case 405: reason = "Method Not Allowed"; break;
    case 413: reason = "Payload Too Large"; break;
    case 500: reason = "Internal Server Error"; break;
    default:  reason = "Error"; break;
    }
    n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %lu\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-cache\r\n\r\n",
        status, reason, ctype, (unsigned long)len);
    send_all(fd, hdr, (size_t)n);
    if (len) send_all(fd, body, len);
}

/* --------------------- camera day/night + LEDs + web ---------------- */
/*
 * The AK3918 board has:
 *   GPIO51 - white LED      (1 = on, 0 = off)
 *   GPIO58 - IR LED         (1 = on, 0 = off)
 *   GPIO10/11 - IR-cut H-bridge: pulse one high/other low for ~150 ms,
 *               then both low (never hold the coil energized).
 * onvifd owns these GPIOs, the settings file and the /cam web UI.
 * The RTSP process is told the ISP mode over loopback UDP 8556 ("MODE 1"
 * = day, "MODE 0" = night) and sends back AE luminance ("LUMI ...") on
 * the same UDP port it already uses for motion (8555).
 */
#define CAM_SETTINGS_DEFAULT "/mnt/sdcard/Factory/cam_settings.conf"
#define CAM_GPIO_WHITE   "/sys/user-gpio/gpio-51"
#define CAM_GPIO_IR      "/sys/user-gpio/gpio-58"
#define CAM_GPIO_IRCUT_A "/sys/user-gpio/gpio-10"
#define CAM_GPIO_IRCUT_B "/sys/user-gpio/gpio-11"
#define CAM_CMD_PORT     8556

enum cam_mode { CAM_MODE_DAY = 0, CAM_MODE_NIGHT = 1, CAM_MODE_AUTO = 2 };
enum cam_auto_source { CAM_AUTO_SCHEDULE = 0, CAM_AUTO_LUMI = 1 };
enum cam_led_policy {
    CAM_LED_OFF = 0,
    CAM_LED_ON = 1,
    CAM_LED_DAY = 2,
    CAM_LED_NIGHT = 3,
    CAM_LED_NIGHT_MOTION = 4
};

struct cam_cfg {
    int mode;
    int auto_source;
    int night_start;       /* minutes since local midnight */
    int night_end;
    int lumi_thresh;
    int lumi_hyst;
    int ir_led;
    int white_led;
    int ircut_swap;
    int ircut_pulse_ms;
};

static pthread_mutex_t g_cam_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cam_cfg g_cfg;
static char g_cfg_path[256] = CAM_SETTINGS_DEFAULT;
static volatile int g_cam_run = 0;
static int g_cam_thread_ok = 0;
static pthread_t g_cam_tid;
static int g_cam_cmd_fd = -1;
static struct sockaddr_in g_cam_cmd_dest;

/* Runtime state, protected by g_cam_lock. */
static int g_cam_night = 0;            /* effective mode: 0 day, 1 night */
static int g_cam_applied_night = -1;
static int g_cam_applied_swap = -1;
static int g_cam_applied_ir = -1;
static int g_cam_applied_white = -1;
static long g_lumi_avg = -1;
static long g_lumi_comp = -1;
static long g_lumi_dark = -1;
static long g_ae_exp = -1, g_ae_again = -1, g_ae_dgain = -1, g_ae_ispdgain = -1;
static unsigned long long g_lumi_ms = 0;
static int g_cam_last_mode_sent = -1;
static unsigned long long g_cam_last_mode_ms = 0;
static unsigned int g_cam_pulses = 0;

static void cam_cfg_defaults(void)
{
    g_cfg.mode = CAM_MODE_AUTO;
    g_cfg.auto_source = CAM_AUTO_SCHEDULE;
    g_cfg.night_start = 18 * 60;
    g_cfg.night_end = 7 * 60;
    g_cfg.lumi_thresh = 45;
    g_cfg.lumi_hyst = 10;
    g_cfg.ir_led = CAM_LED_NIGHT;
    g_cfg.white_led = CAM_LED_OFF;
    g_cfg.ircut_swap = 0;
    g_cfg.ircut_pulse_ms = 150;
}

static char *cam_trim(char *s)
{
    char *e;
    while (*s && isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static int cam_parse_hhmm(const char *s, int *out_min)
{
    int h = -1, m = -1;
    char tail = 0;
    if (!s || !*s) return 0;
    if (sscanf(s, "%d:%d%c", &h, &m, &tail) < 2 || tail != 0) return 0;
    if (h == 23 && m == 59) { /* allow 24:00 only as end? keep simple: reject */ }
    if (h < 0 || h > 23 || m < 0 || m > 59) return 0;
    *out_min = h * 60 + m;
    return 1;
}

static void cam_fmt_hhmm(int min, char *out, size_t outsz)
{
    if (min < 0) min = 0;
    if (min > 23 * 60 + 59) min = 23 * 60 + 59;
    snprintf(out, outsz, "%02d:%02d", min / 60, min % 60);
}

static int cam_parse_mode(const char *s, int *out)
{
    if (!s) return 0;
    if (strcasecmp(s, "day") == 0 || strcmp(s, "0") == 0) { *out = CAM_MODE_DAY; return 1; }
    if (strcasecmp(s, "night") == 0 || strcmp(s, "1") == 0) { *out = CAM_MODE_NIGHT; return 1; }
    if (strcasecmp(s, "auto") == 0 || strcmp(s, "2") == 0) { *out = CAM_MODE_AUTO; return 1; }
    return 0;
}

static int cam_parse_auto_source(const char *s, int *out)
{
    if (!s) return 0;
    if (strcasecmp(s, "schedule") == 0 || strcmp(s, "0") == 0) { *out = CAM_AUTO_SCHEDULE; return 1; }
    if (strcasecmp(s, "lumi") == 0 || strcmp(s, "1") == 0) { *out = CAM_AUTO_LUMI; return 1; }
    return 0;
}

static int cam_parse_led(const char *s, int *out)
{
    if (!s) return 0;
    if (strcasecmp(s, "off") == 0 || strcmp(s, "0") == 0) { *out = CAM_LED_OFF; return 1; }
    if (strcasecmp(s, "on") == 0 || strcmp(s, "1") == 0) { *out = CAM_LED_ON; return 1; }
    if (strcasecmp(s, "day") == 0 || strcmp(s, "2") == 0) { *out = CAM_LED_DAY; return 1; }
    if (strcasecmp(s, "night") == 0 || strcmp(s, "3") == 0) { *out = CAM_LED_NIGHT; return 1; }
    if (strcasecmp(s, "night_motion") == 0 || strcmp(s, "4") == 0) { *out = CAM_LED_NIGHT_MOTION; return 1; }
    return 0;
}

static const char *cam_led_name(int v)
{
    switch (v) {
    case CAM_LED_ON: return "on";
    case CAM_LED_DAY: return "day";
    case CAM_LED_NIGHT: return "night";
    case CAM_LED_NIGHT_MOTION: return "night_motion";
    default: return "off";
    }
}

static const char *cam_mode_name(int v)
{
    switch (v) {
    case CAM_MODE_DAY: return "day";
    case CAM_MODE_NIGHT: return "night";
    default: return "auto";
    }
}

static const char *cam_auto_name(int v)
{
    return (v == CAM_AUTO_LUMI) ? "lumi" : "schedule";
}

static int cam_clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Must be called with g_cam_lock held. */
static void cam_load_settings_locked(void)
{
    FILE *f;
    char line[256];
    cam_cfg_defaults();
    f = fopen(g_cfg_path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *p = cam_trim(line);
        char *eq, *key, *val;
        if (*p == '#' || *p == 0) continue;
        eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        key = cam_trim(p);
        val = cam_trim(eq + 1);
        if (strcmp(key, "mode") == 0) {
            int v; if (cam_parse_mode(val, &v)) g_cfg.mode = v;
        } else if (strcmp(key, "auto_source") == 0) {
            int v; if (cam_parse_auto_source(val, &v)) g_cfg.auto_source = v;
        } else if (strcmp(key, "night_start") == 0) {
            int v; if (cam_parse_hhmm(val, &v)) g_cfg.night_start = v;
        } else if (strcmp(key, "night_end") == 0) {
            int v; if (cam_parse_hhmm(val, &v)) g_cfg.night_end = v;
        } else if (strcmp(key, "lumi_thresh") == 0) {
            g_cfg.lumi_thresh = cam_clamp_int(atoi(val), 0, 255);
        } else if (strcmp(key, "lumi_hyst") == 0) {
            g_cfg.lumi_hyst = cam_clamp_int(atoi(val), 0, 128);
        } else if (strcmp(key, "ir_led") == 0) {
            int v; if (cam_parse_led(val, &v)) g_cfg.ir_led = v;
        } else if (strcmp(key, "white_led") == 0) {
            int v; if (cam_parse_led(val, &v)) g_cfg.white_led = v;
        } else if (strcmp(key, "ircut_swap") == 0) {
            g_cfg.ircut_swap = atoi(val) ? 1 : 0;
        } else if (strcmp(key, "ircut_pulse_ms") == 0) {
            g_cfg.ircut_pulse_ms = cam_clamp_int(atoi(val), 50, 1000);
        }
    }
    fclose(f);
}

/* Must be called with g_cam_lock held. */
static void cam_save_settings_locked(void)
{
    char tmp[300];
    char t1[8], t2[8];
    FILE *f;
    int ok;
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_cfg_path);
    f = fopen(tmp, "w");
    if (!f) {
        log_msg("cam: cannot write %s: %s", tmp, strerror(errno));
        return;
    }
    cam_fmt_hhmm(g_cfg.night_start, t1, sizeof(t1));
    cam_fmt_hhmm(g_cfg.night_end, t2, sizeof(t2));
    fprintf(f, "# Anyka AK3918 local camera day/night settings\n");
    fprintf(f, "mode=%s\n", cam_mode_name(g_cfg.mode));
    fprintf(f, "auto_source=%s\n", cam_auto_name(g_cfg.auto_source));
    fprintf(f, "night_start=%s\n", t1);
    fprintf(f, "night_end=%s\n", t2);
    fprintf(f, "lumi_thresh=%d\n", g_cfg.lumi_thresh);
    fprintf(f, "lumi_hyst=%d\n", g_cfg.lumi_hyst);
    fprintf(f, "ir_led=%s\n", cam_led_name(g_cfg.ir_led));
    fprintf(f, "white_led=%s\n", cam_led_name(g_cfg.white_led));
    fprintf(f, "ircut_swap=%d\n", g_cfg.ircut_swap);
    fprintf(f, "ircut_pulse_ms=%d\n", g_cfg.ircut_pulse_ms);
    ok = (fclose(f) == 0);
    if (ok) {
        if (rename(tmp, g_cfg_path) != 0) {
            remove(g_cfg_path);
            if (rename(tmp, g_cfg_path) != 0) {
                log_msg("cam: rename %s -> %s failed: %s", tmp, g_cfg_path, strerror(errno));
                remove(tmp);
                return;
            }
        }
        log_msg("cam: settings saved to %s", g_cfg_path);
    } else {
        log_msg("cam: write/close %s failed: %s", tmp, strerror(errno));
        remove(tmp);
    }
}

static int cam_hex(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void cam_urldecode(const char *src, size_t len, char *dst, size_t dstsz)
{
    size_t i, j = 0;
    if (!dstsz) return;
    for (i = 0; i < len && j + 1 < dstsz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '+') {
            dst[j++] = ' ';
        } else if (c == '%' && i + 2 < len) {
            int h = cam_hex((unsigned char)src[i + 1]);
            int l = cam_hex((unsigned char)src[i + 2]);
            if (h >= 0 && l >= 0) {
                dst[j++] = (char)((h << 4) | l);
                i += 2;
            } else {
                dst[j++] = (char)c;
            }
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = 0;
}

static int cam_form_get(const char *body, const char *key, char *out, size_t outsz)
{
    const char *p;
    size_t klen = strlen(key);
    if (!outsz) return 0;
    out[0] = 0;
    if (!body) return 0;
    p = body;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t plen = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = (const char *)memchr(p, '=', plen);
        const char *v = p;
        size_t vlen = 0;
        char kbuf[64];
        if (eq) {
            v = eq + 1;
            vlen = plen - (size_t)(eq - p) - 1;
        }
        if (eq) cam_urldecode(p, (size_t)(eq - p), kbuf, sizeof(kbuf));
        else cam_urldecode(p, plen, kbuf, sizeof(kbuf));
        if (strlen(kbuf) == klen && strcmp(kbuf, key) == 0) {
            cam_urldecode(v, vlen, out, outsz);
            return 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}

static int cam_rule_on(int policy, int night, int motion)
{
    switch (policy) {
    case CAM_LED_ON: return 1;
    case CAM_LED_DAY: return night ? 0 : 1;
    case CAM_LED_NIGHT: return night ? 1 : 0;
    case CAM_LED_NIGHT_MOTION: return (night && motion) ? 1 : 0;
    default: return 0;
    }
}

static void cam_gpio_write(const char *path, int val)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        log_msg("cam: open %s for write failed: %s", path, strerror(errno));
        return;
    }
    fputs(val ? "1" : "0", f);
    if (fclose(f) != 0)
        log_msg("cam: write %s=%d failed: %s", path, val, strerror(errno));
}

/* Directional H-bridge pulse: drive one side high, the other low for
 * pulse_ms, then release both.  Normal polarity: day -> 10=1,11=0;
 * night -> 10=0,11=1.  swap=1 inverts the direction. */
static void cam_ircut_pulse(int night, int swap, int pulse_ms)
{
    int a_high;
    if (pulse_ms < 50) pulse_ms = 50;
    if (pulse_ms > 1000) pulse_ms = 1000;
    if (swap) {
        a_high = night ? 1 : 0;
    } else {
        a_high = night ? 0 : 1;
    }
    cam_gpio_write(CAM_GPIO_IRCUT_A, a_high ? 1 : 0);
    cam_gpio_write(CAM_GPIO_IRCUT_B, a_high ? 0 : 1);
    usleep((useconds_t)pulse_ms * 1000);
    cam_gpio_write(CAM_GPIO_IRCUT_A, 0);
    cam_gpio_write(CAM_GPIO_IRCUT_B, 0);
}

static void cam_lumi_update(const char *buf)
{
    long a, c, d, exp, ag, dg, ig;
    if (sscanf(buf, "LUMI %ld %ld %ld %ld %ld %ld %ld",
               &a, &c, &d, &exp, &ag, &dg, &ig) == 7) {
        pthread_mutex_lock(&g_cam_lock);
        g_lumi_avg = a;
        g_lumi_comp = c;
        g_lumi_dark = d;
        g_ae_exp = exp;
        g_ae_again = ag;
        g_ae_dgain = dg;
        g_ae_ispdgain = ig;
        g_lumi_ms = (unsigned long long)time(NULL) * 1000ULL;
        pthread_mutex_unlock(&g_cam_lock);
    }
}

static void *cam_thread_func(void *arg)
{
    (void)arg;
    while (!g_stop && g_cam_run) {
        struct cam_cfg cfg;
        struct tm tm;
        time_t now;
        int have_time, motion, night, ir_on, white_on;
        long lumi;
        unsigned long long lumi_ms;
        int need_pulse, need_ir, need_white;

        pthread_mutex_lock(&g_lock);
        motion = g_last_state ? 1 : 0;
        pthread_mutex_unlock(&g_lock);

        now = time(NULL);
        localtime_r(&now, &tm);
        have_time = (tm.tm_year + 1900 >= 2024) ? 1 : 0;

        pthread_mutex_lock(&g_cam_lock);
        cfg = g_cfg;
        lumi = g_lumi_avg;
        lumi_ms = g_lumi_ms;
        night = g_cam_night;

        if (cfg.mode == CAM_MODE_DAY) {
            night = 0;
        } else if (cfg.mode == CAM_MODE_NIGHT) {
            night = 1;
        } else if (cfg.auto_source == CAM_AUTO_LUMI) {
            unsigned long long now_ms = (unsigned long long)now * 1000ULL;
            if (lumi >= 0 && lumi_ms > 0 && now_ms >= lumi_ms &&
                (now_ms - lumi_ms) <= 15000ULL) {
                if (lumi <= cfg.lumi_thresh)
                    night = 1;
                else if (lumi >= cfg.lumi_thresh + cfg.lumi_hyst)
                    night = 0;
            }
        } else { /* schedule */
            if (have_time) {
                int m = tm.tm_hour * 60 + tm.tm_min;
                int s = cfg.night_start, e = cfg.night_end;
                if (s == e)
                    night = 0;
                else if (s < e)
                    night = (m >= s && m < e) ? 1 : 0;
                else
                    night = (m >= s || m < e) ? 1 : 0;
            }
        }
        g_cam_night = night;
        ir_on = cam_rule_on(cfg.ir_led, night, motion);
        white_on = cam_rule_on(cfg.white_led, night, motion);

        need_pulse = (g_cam_applied_night != night) ||
                     (g_cam_applied_swap != cfg.ircut_swap) ||
                     (g_cam_applied_night < 0);
        need_ir = (g_cam_applied_ir != ir_on);
        need_white = (g_cam_applied_white != white_on);

        if (need_ir) {
            cam_gpio_write(CAM_GPIO_IR, ir_on);
            g_cam_applied_ir = ir_on;
        }
        if (need_white) {
            cam_gpio_write(CAM_GPIO_WHITE, white_on);
            g_cam_applied_white = white_on;
        }
        if (need_pulse) {
            cam_ircut_pulse(night, cfg.ircut_swap, cfg.ircut_pulse_ms);
            g_cam_applied_night = night;
            g_cam_applied_swap = cfg.ircut_swap;
            g_cam_pulses++;
            log_msg("cam: %s (mode=%s auto=%s lumi=%ld thresh=%d) "
                    "ircut pulse #%u swap=%d pulse=%dms -> ir_led=%d white_led=%d",
                    night ? "NIGHT" : "DAY", cam_mode_name(cfg.mode),
                    cam_auto_name(cfg.auto_source), lumi, cfg.lumi_thresh,
                    g_cam_pulses, cfg.ircut_swap, cfg.ircut_pulse_ms,
                    ir_on, white_on);
        } else if (need_ir || need_white) {
            log_msg("cam: %s motion=%d -> ir_led=%d white_led=%d",
                    night ? "NIGHT" : "DAY", motion, ir_on, white_on);
        }

        /* Tell rtsp_md the ISP mode; repeat every 3 s to survive restarts. */
        {
            int mode_byte = night ? 0 : 1; /* "MODE 1" day, "MODE 0" night */
            unsigned long long now_ms = (unsigned long long)now * 1000ULL;
            int do_send = (g_cam_last_mode_sent != mode_byte) ||
                          (now_ms >= g_cam_last_mode_ms &&
                           (now_ms - g_cam_last_mode_ms) >= 3000ULL);
            if (do_send && g_cam_cmd_fd >= 0) {
                char mb[32];
                int mn = snprintf(mb, sizeof(mb), "MODE %d\n", mode_byte);
                if (mn > 0)
                    (void)sendto(g_cam_cmd_fd, mb, (size_t)mn, 0,
                                 (struct sockaddr *)&g_cam_cmd_dest,
                                 sizeof(g_cam_cmd_dest));
                g_cam_last_mode_sent = mode_byte;
                g_cam_last_mode_ms = now_ms;
            }
        }
        pthread_mutex_unlock(&g_cam_lock);
        usleep(250000);
    }
    return NULL;
}

static void cam_status_line(char *out, size_t outsz)
{
    char t1[8], t2[8];
    pthread_mutex_lock(&g_cam_lock);
    cam_fmt_hhmm(g_cfg.night_start, t1, sizeof(t1));
    cam_fmt_hhmm(g_cfg.night_end, t2, sizeof(t2));
    snprintf(out, outsz,
             "cam_night=%d cam_mode=%s cam_auto=%s night=%s-%s "
             "ir_led=%s white_led=%s ir_on=%d white_on=%d "
             "lumi=%ld ircut_swap=%d pulses=%u\n",
             g_cam_night, cam_mode_name(g_cfg.mode),
             cam_auto_name(g_cfg.auto_source), t1, t2,
             cam_led_name(g_cfg.ir_led), cam_led_name(g_cfg.white_led),
             g_cam_applied_ir, g_cam_applied_white, g_lumi_avg,
             g_cfg.ircut_swap, g_cam_pulses);
    pthread_mutex_unlock(&g_cam_lock);
}

static const char *cam_sel(int cond)
{
    return cond ? " selected" : "";
}

static void cam_handle_get(int fd, const char *path)
{
    struct sbuf sb;
    char ts[64], lumi_s[64];
    char t1[8], t2[8];
    struct cam_cfg cfg;
    int night, motion, ir_on, white_on, swap;
    long lumi;
    time_t now = time(NULL);
    struct tm tm;
    int saved = (strstr(path, "saved=1") != NULL);

    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

    pthread_mutex_lock(&g_lock);
    motion = g_last_state ? 1 : 0;
    pthread_mutex_unlock(&g_lock);

    pthread_mutex_lock(&g_cam_lock);
    cfg = g_cfg;
    night = g_cam_night;
    lumi = g_lumi_avg;
    ir_on = g_cam_applied_ir;
    white_on = g_cam_applied_white;
    swap = g_cfg.ircut_swap;
    cam_fmt_hhmm(cfg.night_start, t1, sizeof(t1));
    cam_fmt_hhmm(cfg.night_end, t2, sizeof(t2));
    pthread_mutex_unlock(&g_cam_lock);

    if (lumi >= 0) snprintf(lumi_s, sizeof(lumi_s), "%ld", lumi);
    else snprintf(lumi_s, sizeof(lumi_s), "немає даних");

    sb_init(&sb);
    sb_add(&sb,
        "<!doctype html><html><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
        "<title>Камера AK3918 — день/ніч, LED, IR-cut</title>"
        "<style>"
        "body{font-family:Arial,Helvetica,sans-serif;max-width:680px;margin:14px auto;padding:0 12px;color:#222}"
        "fieldset{margin:12px 0;padding:8px 14px;border:1px solid #bbb;border-radius:6px}"
        "legend{font-weight:bold} label{display:block;margin:8px 0}"
        "select,input[type=number],input[type=text],input[type=time]{font-size:15px;padding:3px 6px}"
        ".st{background:#f2f2f2;padding:8px 12px;border-radius:6px;line-height:1.5}"
        ".ok{color:#060;font-weight:bold} button{font-size:15px;padding:6px 14px;margin:4px 4px 4px 0;cursor:pointer}"
        "small{color:#555}"
        "</style></head><body>");
    sb_add(&sb, "<h2>Камера AK3918 — день/ніч, LED, IR-cut</h2>");
    if (saved) sb_add(&sb, "<p class=\"ok\">Налаштування збережено.</p>");
    sb_add(&sb,
        "<div class=\"st\">Стан: <b>%s</b> &nbsp; Час камери: %s<br>"
        "IR-cut: %s &nbsp; IR LED (58): %s &nbsp; Білий LED (51): %s<br>"
        "Рух: %s &nbsp; Яскравість AE (lumi): %s<br>"
        "Файл налаштувань: <code>%s</code> &nbsp; <a href=\"/status\">/status</a></div>",
        night ? "НІЧ" : "ДЕНЬ", ts,
        night ? "ВИМКНЕНО (ніч)" : "УВІМКНЕНО (день)",
        ir_on > 0 ? "УВІМКНЕНО" : (ir_on == 0 ? "вимкнено" : "?"),
        white_on > 0 ? "УВІМКНЕНО" : (white_on == 0 ? "вимкнено" : "?"),
        motion ? "Є" : "немає", lumi_s, g_cfg_path);

    sb_add(&sb,
        "<form method=\"post\" action=\"/cam\" style=\"display:inline\">"
        "<input type=\"hidden\" name=\"quick\" value=\"day\">"
        "<button type=\"submit\">Швидко: День</button></form>"
        "<form method=\"post\" action=\"/cam\" style=\"display:inline\">"
        "<input type=\"hidden\" name=\"quick\" value=\"night\">"
        "<button type=\"submit\">Швидко: Ніч</button></form>");

    sb_add(&sb, "<form method=\"post\" action=\"/cam\">");
    sb_add(&sb,
        "<fieldset><legend>Режим день/ніч</legend>"
        "<label>Режим: <select name=\"mode\">"
        "<option value=\"day\"%s>День (вручну)</option>"
        "<option value=\"night\"%s>Ніч (вручну)</option>"
        "<option value=\"auto\"%s>Авто</option></select></label>",
        cam_sel(cfg.mode == CAM_MODE_DAY),
        cam_sel(cfg.mode == CAM_MODE_NIGHT),
        cam_sel(cfg.mode == CAM_MODE_AUTO));
    sb_add(&sb,
        "<label>Авто-режим визначати: <select name=\"auto_source\">"
        "<option value=\"schedule\"%s>За розкладом (час камери)</option>"
        "<option value=\"lumi\"%s>За яскравістю кадру (AE)</option></select></label>",
        cam_sel(cfg.auto_source == CAM_AUTO_SCHEDULE),
        cam_sel(cfg.auto_source == CAM_AUTO_LUMI));
    sb_add(&sb,
        "<label>Ніч починається: <input type=\"time\" name=\"night_start\" value=\"%s\"></label>"
        "<label>Ніч закінчується: <input type=\"time\" name=\"night_end\" value=\"%s\"></label>",
        t1, t2);
    sb_add(&sb,
        "<label>Поріг яскравості ніч (lumi ≤): <input type=\"number\" name=\"lumi_thresh\" min=\"0\" max=\"255\" value=\"%d\"></label>"
        "<label>Гістерезис (lumi ≥ поріг+): <input type=\"number\" name=\"lumi_hyst\" min=\"0\" max=\"128\" value=\"%d\"></label>"
        "<small>Працює для режиму Авто + За яскравістю. Якщо яскравість нижче порогу — ніч, вище поріг+гістерезис — день.</small>",
        cfg.lumi_thresh, cfg.lumi_hyst);
    sb_add(&sb, "</fieldset>");

    sb_add(&sb,
        "<fieldset><legend>Коли вмикати діоди</legend>"
        "<label>IR LED (підсвітка, GPIO58): <select name=\"ir_led\">"
        "<option value=\"off\"%s>Вимкнено завжди</option>"
        "<option value=\"on\"%s>Увімкнено завжди</option>"
        "<option value=\"day\"%s>Увімкнено вдень</option>"
        "<option value=\"night\"%s>Увімкнено вночі (в нічному режимі)</option>"
        "<option value=\"night_motion\"%s>Увімкнено вночі при русі</option>"
        "</select></label>",
        cam_sel(cfg.ir_led == CAM_LED_OFF),
        cam_sel(cfg.ir_led == CAM_LED_ON),
        cam_sel(cfg.ir_led == CAM_LED_DAY),
        cam_sel(cfg.ir_led == CAM_LED_NIGHT),
        cam_sel(cfg.ir_led == CAM_LED_NIGHT_MOTION));
    sb_add(&sb,
        "<label>Білий LED / прожектор (GPIO51): <select name=\"white_led\">"
        "<option value=\"off\"%s>Вимкнено завжди</option>"
        "<option value=\"on\"%s>Увімкнено завжди</option>"
        "<option value=\"day\"%s>Увімкнено вдень</option>"
        "<option value=\"night\"%s>Увімкнено вночі</option>"
        "<option value=\"night_motion\"%s>Увімкнено вночі при русі</option>"
        "</select></label>",
        cam_sel(cfg.white_led == CAM_LED_OFF),
        cam_sel(cfg.white_led == CAM_LED_ON),
        cam_sel(cfg.white_led == CAM_LED_DAY),
        cam_sel(cfg.white_led == CAM_LED_NIGHT),
        cam_sel(cfg.white_led == CAM_LED_NIGHT_MOTION));
    sb_add(&sb, "</fieldset>");

    sb_add(&sb,
        "<fieldset><legend>IR-cut (H-міст GPIO10/11)</legend>"
        "<label>Полярність імпульсу: <select name=\"ircut_swap\">"
        "<option value=\"0\"%s>Звичайна (день: 10=1,11=0; ніч: 10=0,11=1)</option>"
        "<option value=\"1\"%s>Інвертована (якщо день і ніч переплутані)</option>"
        "</select></label>"
        "<label>Тривалість імпульсу, мс: <input type=\"number\" name=\"ircut_pulse_ms\" min=\"50\" max=\"1000\" value=\"%d\"></label>"
        "<small>Фільтр керується коротким імпульсом; тримати GPIO постійно увімкненими не можна.</small>",
        cam_sel(swap == 0), cam_sel(swap == 1), cfg.ircut_pulse_ms);
    sb_add(&sb, "</fieldset>");

    sb_add(&sb,
        "<button type=\"submit\">Зберегти налаштування</button>"
        "</form>"
        "<p><small>Налаштування зберігаються у файлі на SD-картці та діють після перезавантаження. "
        "Веб-інтерфейс працює лише в довіреній локальній мережі (без пароля).</small></p>"
        "</body></html>\n");

    if (sb.err || !sb.p) {
        sb_free(&sb);
        http_reply(fd, 500, "text/plain; charset=utf-8", "html error\n", 11);
        return;
    }
    http_reply(fd, 200, "text/html; charset=utf-8", sb.p, sb.len);
    sb_free(&sb);
}

static void cam_handle_api(int fd)
{
    char body[1024], t1[8], t2[8], ts[64];
    struct cam_cfg cfg;
    int night, motion, ir_on, white_on;
    long lumi;
    time_t now = time(NULL);
    struct tm tm;

    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    pthread_mutex_lock(&g_lock);
    motion = g_last_state ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_cam_lock);
    cfg = g_cfg;
    night = g_cam_night;
    lumi = g_lumi_avg;
    ir_on = g_cam_applied_ir;
    white_on = g_cam_applied_white;
    cam_fmt_hhmm(cfg.night_start, t1, sizeof(t1));
    cam_fmt_hhmm(cfg.night_end, t2, sizeof(t2));
    pthread_mutex_unlock(&g_cam_lock);

    snprintf(body, sizeof(body),
        "{\"state\":\"%s\",\"mode\":\"%s\",\"auto_source\":\"%s\","
        "\"night_start\":\"%s\",\"night_end\":\"%s\","
        "\"lumi_thresh\":%d,\"lumi_hyst\":%d,\"ir_led\":\"%s\","
        "\"white_led\":\"%s\",\"ircut_swap\":%d,\"ircut_pulse_ms\":%d,"
        "\"lumi\":%ld,\"motion\":%d,\"ir_on\":%d,\"white_on\":%d,"
        "\"pulses\":%u,\"time\":\"%s\",\"settings_file\":\"%s\"}\n",
        night ? "night" : "day", cam_mode_name(cfg.mode),
        cam_auto_name(cfg.auto_source), t1, t2,
        cfg.lumi_thresh, cfg.lumi_hyst, cam_led_name(cfg.ir_led),
        cam_led_name(cfg.white_led), cfg.ircut_swap, cfg.ircut_pulse_ms,
        lumi, motion, ir_on, white_on, g_cam_pulses, ts, g_cfg_path);
    http_reply(fd, 200, "application/json; charset=utf-8", body, strlen(body));
}

static void cam_http_redirect(int fd, const char *loc)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 303 See Other\r\n"
        "Location: %s\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-cache\r\n\r\n", loc);
    if (n > 0) send_all(fd, hdr, (size_t)n);
}

static void cam_handle_post(int fd, const char *path, const char *body, size_t len)
{
    char val[128];
    int changed = 0;
    (void)path;
    (void)len;

    if (cam_form_get(body, "quick", val, sizeof(val))) {
        int v;
        if (cam_parse_mode(val, &v) && v != CAM_MODE_AUTO) {
            pthread_mutex_lock(&g_cam_lock);
            g_cfg.mode = v;
            cam_save_settings_locked();
            pthread_mutex_unlock(&g_cam_lock);
            log_msg("cam: quick mode=%s", cam_mode_name(v));
            cam_http_redirect(fd, "/cam?saved=1");
            return;
        }
    }

    pthread_mutex_lock(&g_cam_lock);
    if (cam_form_get(body, "mode", val, sizeof(val))) {
        int v; if (cam_parse_mode(val, &v)) { g_cfg.mode = v; changed = 1; }
    }
    if (cam_form_get(body, "auto_source", val, sizeof(val))) {
        int v; if (cam_parse_auto_source(val, &v)) { g_cfg.auto_source = v; changed = 1; }
    }
    if (cam_form_get(body, "night_start", val, sizeof(val))) {
        int v; if (cam_parse_hhmm(val, &v)) { g_cfg.night_start = v; changed = 1; }
    }
    if (cam_form_get(body, "night_end", val, sizeof(val))) {
        int v; if (cam_parse_hhmm(val, &v)) { g_cfg.night_end = v; changed = 1; }
    }
    if (cam_form_get(body, "lumi_thresh", val, sizeof(val))) {
        g_cfg.lumi_thresh = cam_clamp_int(atoi(val), 0, 255); changed = 1;
    }
    if (cam_form_get(body, "lumi_hyst", val, sizeof(val))) {
        g_cfg.lumi_hyst = cam_clamp_int(atoi(val), 0, 128); changed = 1;
    }
    if (cam_form_get(body, "ir_led", val, sizeof(val))) {
        int v; if (cam_parse_led(val, &v)) { g_cfg.ir_led = v; changed = 1; }
    }
    if (cam_form_get(body, "white_led", val, sizeof(val))) {
        int v; if (cam_parse_led(val, &v)) { g_cfg.white_led = v; changed = 1; }
    }
    if (cam_form_get(body, "ircut_swap", val, sizeof(val))) {
        g_cfg.ircut_swap = atoi(val) ? 1 : 0; changed = 1;
    }
    if (cam_form_get(body, "ircut_pulse_ms", val, sizeof(val))) {
        g_cfg.ircut_pulse_ms = cam_clamp_int(atoi(val), 50, 1000); changed = 1;
    }
    if (changed) cam_save_settings_locked();
    pthread_mutex_unlock(&g_cam_lock);

    if (changed) {
        log_msg("cam: settings updated state=%s mode=%s auto=%s ir_led=%s white_led=%s swap=%d pulse=%d",
                g_cam_night ? "NIGHT" : "DAY", cam_mode_name(g_cfg.mode),
                cam_auto_name(g_cfg.auto_source), cam_led_name(g_cfg.ir_led),
                cam_led_name(g_cfg.white_led), g_cfg.ircut_swap,
                g_cfg.ircut_pulse_ms);
    }
    cam_http_redirect(fd, changed ? "/cam?saved=1" : "/cam");
}

static void cam_init(void)
{
    const char *v = getenv("CAM_SETTINGS_FILE");
    if (v && *v) snprintf(g_cfg_path, sizeof(g_cfg_path), "%s", v);
    pthread_mutex_lock(&g_cam_lock);
    cam_load_settings_locked();
    pthread_mutex_unlock(&g_cam_lock);

    g_cam_cmd_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_cam_cmd_fd >= 0) {
        int fl = fcntl(g_cam_cmd_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(g_cam_cmd_fd, F_SETFL, fl | O_NONBLOCK);
        memset(&g_cam_cmd_dest, 0, sizeof(g_cam_cmd_dest));
        g_cam_cmd_dest.sin_family = AF_INET;
        g_cam_cmd_dest.sin_port = htons(CAM_CMD_PORT);
        g_cam_cmd_dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    log_msg("cam: settings=%s mode=%s auto=%s ir_led=%s white_led=%s swap=%d pulse=%dms",
            g_cfg_path, cam_mode_name(g_cfg.mode), cam_auto_name(g_cfg.auto_source),
            cam_led_name(g_cfg.ir_led), cam_led_name(g_cfg.white_led),
            g_cfg.ircut_swap, g_cfg.ircut_pulse_ms);
}

static void cam_start(void)
{
    g_cam_run = 1;
    if (pthread_create(&g_cam_tid, NULL, cam_thread_func, NULL) == 0) {
        g_cam_thread_ok = 1;
    } else {
        g_cam_run = 0;
        log_msg("cam: pthread_create failed");
    }
}

static void cam_stop(void)
{
    if (g_cam_thread_ok) {
        g_cam_run = 0;
        pthread_join(g_cam_tid, NULL);
        g_cam_thread_ok = 0;
    }
    if (g_cam_cmd_fd >= 0) {
        close(g_cam_cmd_fd);
        g_cam_cmd_fd = -1;
    }
}

static void handle_get(int fd, const char *path)
{
    char body[1024];
    int n;
    if (strncmp(path, "/cam/api", 8) == 0) {
        cam_handle_api(fd);
        return;
    }
    if (strncmp(path, "/cam", 4) == 0 &&
        (path[4] == '\0' || path[4] == '?' || path[4] == '/')) {
        cam_handle_get(fd, path);
        return;
    }
    if (strncmp(path, "/status", 7) == 0) {
        int active, last_state;
        unsigned int last_id, sub_seq;
        unsigned long long head, cursor;
        time_t term;
        char camline[256];
        pthread_mutex_lock(&g_lock);
        active = g_sub_active;
        last_state = g_last_state;
        last_id = g_last_event_id;
        head = g_ring_head;
        cursor = g_sub_cursor;
        term = g_sub_term;
        sub_seq = g_sub_seq;
        pthread_mutex_unlock(&g_lock);
        cam_status_line(camline, sizeof(camline));
        n = snprintf(body, sizeof(body),
            "onvifd ok\n"
            "motion=%d last_event_id=%u have_state=%d ring_head=%llu\n"
            "sub_active=%d sub_seq=%u sub_cursor=%llu sub_term=%ld\n"
            "event_mode=%d uptime_term=%ld\n"
            "%s",
            last_state, last_id, g_have_state, head,
            active, sub_seq, cursor, (long)term,
            g_event_mode, (long)term, camline);
    } else if (strncmp(path, "/test/motion", 12) == 0) {
        const char *q = strchr(path, '?');
        int state = 0;
        if (q) {
            const char *p = strstr(q, "state=");
            if (p) state = atoi(p + 6) ? 1 : 0;
        }
        motion_test_set(state);
        n = snprintf(body, sizeof(body), "test motion state=%d\n", state);
    } else if (strcmp(path, "/") == 0) {
        static const char page[] =
            "<!doctype html><html><head><meta charset=\"utf-8\">"
            "<title>Anyka local camera</title></head><body>"
            "<h3>Anyka AK3918 local camera</h3><ul>"
            "<li><a href=\"/cam\">Налаштування камери: день/ніч, LED, IR-cut</a></li>"
            "<li><a href=\"/status\">Статус (текст)</a></li>"
            "<li><a href=\"/cam/api\">API налаштувань (JSON)</a></li>"
            "</ul></body></html>\n";
        http_reply(fd, 200, "text/html; charset=utf-8", page, strlen(page));
        return;
    } else {
        http_reply(fd, 404, "text/plain; charset=utf-8", "not found\n", 10);
        return;
    }
    http_reply(fd, 200, "text/plain; charset=utf-8", body, (size_t)n);
}

struct conn_arg {
    int fd;
};

static void *conn_thread(void *arg)
{
    int fd = ((struct conn_arg *)arg)->fd;
    char hdr[8192];
    size_t hlen = 0;
    ssize_t n;
    int got_hdr = 0;
    char *hdr_end = NULL;
    char method[16] = "";
    char path[256] = "";
    char host[128] = "";
    char ctype_req[128] = "";
    int content_length = 0;
    int expect_continue = 0;
    char *body = NULL;
    struct sbuf out;
    int status = 200;
    struct timeval tv;

    free(arg);
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    while (hlen < sizeof(hdr) - 1) {
        n = recv(fd, hdr + hlen, sizeof(hdr) - 1 - hlen, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            goto done;
        }
        if (n == 0) break;
        hlen += (size_t)n;
        hdr[hlen] = 0;
        hdr_end = strstr(hdr, "\r\n\r\n");
        if (hdr_end) {
            got_hdr = 1;
            break;
        }
    }
    if (!got_hdr) {
        http_reply(fd, 400, "text/plain; charset=utf-8", "bad request\n", 12);
        goto done;
    }
    {
        size_t hdr_bytes = (size_t)(hdr_end - hdr) + 4;
        char *save = NULL, *line;
        char *copy = (char *)malloc(hdr_bytes + 1);
        if (!copy) goto done;
        memcpy(copy, hdr, hdr_bytes);
        copy[hdr_bytes] = 0;
        line = strtok_r(copy, "\r\n", &save);
        if (line) {
            sscanf(line, "%15s %255s", method, path);
            while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
                char *colon = strchr(line, ':');
                if (!colon) continue;
                *colon = 0;
                {
                    char *v = colon + 1;
                    while (*v && isspace((unsigned char)*v)) v++;
                    if (strcasecmp(line, "Host") == 0)
                        sanitize_host(v, host, sizeof(host));
                    else if (strcasecmp(line, "Content-Length") == 0)
                        content_length = atoi(v);
                    else if (strcasecmp(line, "Expect") == 0 &&
                             strcasestr(v, "100-continue") != NULL)
                        expect_continue = 1;
                    else if (strcasecmp(line, "Content-Type") == 0)
                        snprintf(ctype_req, sizeof(ctype_req), "%s", v);
                }
            }
        }
        free(copy);
    }
    (void)ctype_req;
    if (!host[0]) sanitize_host("127.0.0.1", host, sizeof(host));

    if (strcmp(method, "GET") == 0) {
        handle_get(fd, path);
        goto done;
    }
    if (strcmp(method, "POST") != 0) {
        http_reply(fd, 405, "text/plain; charset=utf-8", "method not allowed\n", 19);
        goto done;
    }
    {
        int is_cam_post = (strncmp(path, "/cam", 4) == 0 &&
                           (path[4] == '\0' || path[4] == '?' || path[4] == '/'));
    if (content_length < 0 || content_length > MAX_HTTP_BODY) {
        http_reply(fd, 413, "text/plain; charset=utf-8", "too large\n", 10);
        goto done;
    }
    if (expect_continue) {
        const char *cont = "HTTP/1.1 100 Continue\r\n\r\n";
        send_all(fd, cont, strlen(cont));
    }
    body = (char *)malloc((size_t)content_length + 1);
    if (!body) goto done;
    {
        size_t have = hlen - ((size_t)(hdr_end - hdr) + 4);
        size_t need = (size_t)content_length;
        if (have > need) have = need;
        if (have > 0) {
            memcpy(body, hdr_end + 4, have);
        }
        while (have < need) {
            n = recv(fd, body + have, need - have, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            have += (size_t)n;
        }
        body[have] = 0;
        if (have != need) {
            http_reply(fd, 400, "text/plain; charset=utf-8", "short body\n", 11);
            goto done;
        }
    }

    if (is_cam_post) {
        cam_handle_post(fd, path, body, (size_t)content_length);
        goto done;
    }
    }

    sb_init(&out);
    status = handle_soap(path, body, host, &out);
    if (out.err || !out.p) {
        sb_free(&out);
        sb_init(&out);
        status = 500;
        soap_fault(&out, "ActionNotSupported", "Internal error");
    }
    log_msg("%s from %s (%s) -> %d (%lu bytes)", method, host,
            (strlen(path) > 0 ? path : "-"), status, (unsigned long)out.len);
    http_reply(fd, status, "application/soap+xml; charset=utf-8", out.p, out.len);
    sb_free(&out);

done:
    free(body);
    close(fd);
    return NULL;
}

/* ------------------------- network loops -------------------------- */
static void *udp_thread(void *arg)
{
    char buf[256];
    (void)arg;
    while (!g_stop) {
        ssize_t n = recvfrom(g_udp_fd, buf, sizeof(buf) - 1, 0, NULL, NULL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (g_stop) break;
            continue;
        }
        buf[n] = 0;
        {
            int state = 0;
            unsigned int id = 0;
            if (sscanf(buf, "MOTION %d %u", &state, &id) == 2) {
                motion_process(id, state ? 1 : 0, "rtsp");
            } else if (strncmp(buf, "LUMI ", 5) == 0) {
                cam_lumi_update(buf);
            }
        }
    }
    return NULL;
}

static int setup_http(void)
{
    int fd, on = 1;
    struct sockaddr_in sa;
    struct timeval tv;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        log_msg("socket(http) failed: %s", strerror(errno));
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((unsigned short)g_http_port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        log_msg("bind http :%d failed: %s", g_http_port, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, 16) < 0) {
        log_msg("listen http failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static int setup_udp(void)
{
    int fd, on = 1;
    struct sockaddr_in sa;
    struct timeval tv;
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        log_msg("socket(udp) failed: %s", strerror(errno));
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons((unsigned short)g_udp_port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        log_msg("bind udp 127.0.0.1:%d failed: %s", g_udp_port, strerror(errno));
        close(fd);
        return -1;
    }
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static void load_serial_from_sysfs(void)
{
    const char *paths[] = {
        "/sys/class/net/wlan0/address",
        "/sys/class/net/eth0/address",
        NULL
    };
    char mac[64] = "";
    int i;
    for (i = 0; paths[i]; i++) {
        FILE *f = fopen(paths[i], "r");
        if (f) {
            if (fgets(mac, sizeof(mac), f)) {
                char *p = mac;
                while (*p && isspace((unsigned char)*p)) p++;
                {
                    char raw[32];
                    const char *q = p;
                    size_t k = 0;
                    while (*q && !isspace((unsigned char)*q) && k + 1 < sizeof(raw))
                        raw[k++] = *q++;
                    raw[k] = 0;
                    if (k >= 11) {
                        const char *c = raw;
                        while (*c && isxdigit((unsigned char)*c)) c++;
                        if (*c == ':' || *c == '-')
                            snprintf(g_hwaddr, sizeof(g_hwaddr), "%s", raw);
                    }
                }
                if (strlen(p) >= 12) {
                    char clean[32];
                    size_t j = 0;
                    while (*p && j + 1 < sizeof(clean)) {
                        if (isxdigit((unsigned char)*p))
                            clean[j++] = (char)toupper((unsigned char)*p);
                        p++;
                    }
                    clean[j] = 0;
                    if (j >= 6) {
                        snprintf(g_serial, sizeof(g_serial), "AK3918-%s", clean);
                        fclose(f);
                        return;
                    }
                }
            }
            fclose(f);
        }
    }
    snprintf(g_serial, sizeof(g_serial), "AK3918-LOCAL-0001");
}

static void load_config(int argc, char **argv)
{
    const char *v;
    int i;
    pthread_condattr_t cattr;

    v = getenv("ONVIF_HTTP_PORT");
    if (v && atoi(v) > 0) g_http_port = atoi(v);
    v = getenv("ONVIF_UDP_PORT");
    if (v && atoi(v) > 0) g_udp_port = atoi(v);
    v = getenv("ONVIF_MANUFACTURER");
    if (v && *v) snprintf(g_manufacturer, sizeof(g_manufacturer), "%s", v);
    v = getenv("ONVIF_MODEL");
    if (v && *v) snprintf(g_model, sizeof(g_model), "%s", v);
    v = getenv("ONVIF_FIRMWARE");
    if (v && *v) snprintf(g_firmware, sizeof(g_firmware), "%s", v);
    v = getenv("ONVIF_HARDWARE");
    if (v && *v) snprintf(g_hardware, sizeof(g_hardware), "%s", v);
    v = getenv("ONVIF_HOSTNAME");
    if (v && *v) snprintf(g_hostname, sizeof(g_hostname), "%s", v);
    v = getenv("ONVIF_SERIAL");
    if (v && *v) snprintf(g_serial, sizeof(g_serial), "%s", v);
    else load_serial_from_sysfs();
    v = getenv("ONVIF_EVENT_MODE");
    if (v && *v) {
        if (strcasecmp(v, "alarm") == 0 || strcasecmp(v, "motionalarm") == 0)
            g_event_mode = 1;
        else if (strcasecmp(v, "both") == 0)
            g_event_mode = 2;
        else
            g_event_mode = atoi(v);
    }
    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) && i + 1 < argc) {
            g_http_port = atoi(argv[++i]);
        } else if ((strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "--udp-port") == 0) && i + 1 < argc) {
            g_udp_port = atoi(argv[++i]);
        }
    }
    if (g_http_port <= 0) g_http_port = 80;
    if (g_udp_port <= 0) g_udp_port = 8555;

    pthread_condattr_init(&cattr);
    pthread_cond_init(&g_cond, &cattr);
    pthread_condattr_destroy(&cattr);
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    pthread_t udp_tid;
    int have_udp_thread = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    load_config(argc, argv);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    log_msg("starting: http=:%d udp=127.0.0.1:%d model='%s' serial='%s' event_mode=%d",
            g_http_port, g_udp_port, g_model, g_serial, g_event_mode);

    cam_init();

    g_udp_fd = setup_udp();
    if (g_udp_fd >= 0) {
        if (pthread_create(&udp_tid, NULL, udp_thread, NULL) == 0)
            have_udp_thread = 1;
        else
            log_msg("pthread_create(udp) failed");
    }
    g_http_fd = setup_http();
    if (g_http_fd < 0) {
        g_stop = 1;
        cam_stop();
        if (have_udp_thread) pthread_join(udp_tid, NULL);
        return 1;
    }
    cam_start();

    while (!g_stop) {
        int cfd;
        struct sockaddr_in ca;
        socklen_t clen = sizeof(ca);
        struct conn_arg *arg;
        pthread_t tid;
        cfd = accept(g_http_fd, (struct sockaddr *)&ca, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            if (g_stop) break;
            continue;
        }
        arg = (struct conn_arg *)malloc(sizeof(*arg));
        if (!arg) {
            close(cfd);
            continue;
        }
        arg->fd = cfd;
        if (pthread_create(&tid, NULL, conn_thread, arg) == 0) {
            pthread_detach(tid);
        } else {
            log_msg("pthread_create(conn) failed");
            free(arg);
            close(cfd);
        }
    }

    log_msg("stopping");
    cam_stop();
    if (g_http_fd >= 0) close(g_http_fd);
    if (have_udp_thread) pthread_join(udp_tid, NULL);
    if (g_udp_fd >= 0) close(g_udp_fd);
    return 0;
}
