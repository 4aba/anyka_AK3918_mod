#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <getopt.h>

#include "ak_thread.h"
#include "ak_common.h"
#include "ak_vi.h"
#include "ak_venc.h"
#include "ak_rtsp.h"
#include "ak_ai.h"
#include "ak_aenc.h"
#include "ak_drv_ir.h"
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <time.h>
#include <sys/select.h>
#include <ctype.h>
#include <strings.h>
#include "ak_md.h"
#include "ak_vpss.h"

#define IRCUT_A_FILE_NAME       "/sys/user-gpio/gpio-ircut_a"
#define IRLED_FILE_NAME		"/sys/user-gpio/IR_LED"
#define STRING_LEN	            128

enum day_ctrl_level {
	DAY_LEVEL_RESERVED = 0x00,
	DAY_LEVEL_HH,		//high-high
	DAY_LEVEL_HL,		//high-low
	DAY_LEVEL_LH,		//low-high
	DAY_LEVEL_LL,		//low-low
	DAY_LEVEL_MAX
};

enum day_night_switch_mode {
	SET_NIGHT_MODE,
	SET_DAY_MODE,
	SET_AUTO_MODE,
	SET_CLOSE_MODE
};

enum ak_photosensitive_mode {
	HARDWARE_PHOTOSENSITIVE,	// hardware photosensitive
	AUTO_PHOTOSENSITIVE		// auto ir switch
};


struct ak_misc {
    int ircut_run_flag;	    //photosensitive and ircut switch run flag
    int ps_switch_enable;   //store photosensitive switch status
    int day_level_ctrl;		//day level default led-ircut config
    int ipc_run_flag;		//ipc run flag
    int pre_status;			//current state,0 night, 1 day
    void *vi_handle;		//global vi handle
    ak_pthread_t ircut_tid;
	int cur_set_mode;
	int thread_run;
	enum ak_photosensitive_mode ps_mode;
	thread_func ps_fun_thread;// //photosensitive thread function
};


static struct ak_misc misc_ctrl = {0};


#define FIRST_PATH                  "/tmp/isp/"
#define LEN_HINT                    512
#define DEFAULT_MAIN_WIDTH          1280
#define DEFAULT_MAIN_HEIGHT         720
#define DEFAULT_SUB_WIDTH           640
#define DEFAULT_SUB_HEIGHT          480
#define DEFAULT_MAIN_FPS            25
#define DEFAULT_SUB_FPS             25
#define DEFAULT_MINQP               20
#define DEFAULT_MAXQP               51
#define DEFAULT_GOP                 2 
#define DEFAULT_MAIN_MODE           BR_MODE_CBR                                                     //BR_MODE_CBR,BR_MODE_VBR
#define DEFAULT_SUB_MODE            BR_MODE_CBR
#define DEFAULT_MAIN_TYPE           H264_ENC_TYPE	//H264_ENC_TYPE    //HEVC_ENC_TYPE,HEVC_ENC_TYPE
#define DEFAULT_SUB_TYPE            H264_ENC_TYPE	//H264_ENC_TYPE
#define DEFAULT_MAIN_KBPS           2000
#define DEFAULT_SUB_KBPS            200
#define DEFAULT_MAIN_SUFFIX         "vs0"
#define DEFAULT_SUB_SUFFIX          "vs1"

char ac_option_hint[  ][ LEN_HINT ] = {
	"       HELP" ,
	"[NUM]  ( DEFAULT: 1920 )" ,
	"[NUM]  ( DEFAULT: 1080 )" ,
	"[NUM]  ( DEFAULT: 640 )" ,
	"[NUM]  ( DEFAULT: 360 )" ,
	"[NUM]  ( DEFAULT: 2000 )" ,
	"[NUM]  ( DEFAULT: 200 )" ,
	"[NAME] ( DEFAULT: 'vs0' )" ,
	"[NAME] ( DEFAULT: 'vs1' )" ,
	"[NUM]  ( DEFAULT: 50 )" ,
	"[NUM]  ( DEFAULT: 28 )" ,
	"[NUM]  ( DEFAULT: 42 )" ,
};

struct option option_long[ ] = {
	{ "help"             , no_argument       , NULL , 'h' } ,                                   //"       HELP" ,
	{ "main-width"       , required_argument , NULL , 'a' } ,                                   //"[NUM]  ( DEFAULT: 1920 )" ,
	{ "main-height "     , required_argument , NULL , 'b' } ,                                   //"[NUM]  ( DEFAULT: 1080 )" ,
	{ "sub-width"        , required_argument , NULL , 'c' } ,                                   //"[NUM]  ( DEFAULT: 640 )" ,
	{ "sub-height"       , required_argument , NULL , 'd' } ,                                   //"[NUM]  ( DEFAULT: 360 )" ,
	{ "main-kbps"        , required_argument , NULL , 'e' } ,                                   //"[NUM]  ( DEFAULT: 2000 )" ,
	{ "sub-kbps"         , required_argument , NULL , 'f' } ,                                   //"[NUM]  ( DEFAULT: 200 )" ,
	{ "main-chn-name"    , required_argument , NULL , 'n' } ,                                   //"[NAME] ( DEFAULT: 'vs0' )" ,
	{ "sub-chn-name"     , required_argument , NULL , 'o' } ,                                   //"[NAME] ( DEFAULT: 'vs1' )" ,
	{ "gop"              , required_argument , NULL , 'p' } ,                                   //"[NUM]  ( DEFAULT: 50 )" ,
	{ "minqp"            , required_argument , NULL , 'q' } ,                                   //"[NUM]  ( DEFAULT: 28 )" ,
	{ "maxqp"            , required_argument , NULL , 'r' } ,                                   //"[NUM]  ( DEFAULT: 42 )" ,
	/*
	{ "main-fps"         , required_argument , NULL , 'g' } ,                                   //"[NUM]  ( DEFAULT: 25 )" ,
	{ "sub-fps"          , required_argument , NULL , 'i' } ,                                   //"[NUM]  ( DEFAULT: 25 )" ,
	{ "main-video-mode"  , required_argument , NULL , 'j' } ,                                   //"[0|1]  BR_MODE_CBR: 0 | BR_MODE_VBR: 1( DEFAULT: 0 )" ,
	{ "sub-video-mode"   , required_argument , NULL , 'k' } ,                                   //"[0|1]  BR_MODE_CBR: 0 | BR_MODE_VBR: 1( DEFAULT: 0 )" ,
	{ "main-enc-type"    , required_argument , NULL , 'l' } ,                                   //"[0|2]  H264_ENC_TYPE: 0 | HEVC_ENC_TYPE: 2( DEFAULT: 0 )" ,
	{ "sub-enc-type"     , required_argument , NULL , 'm' } ,                                   //"[0|2]  H264_ENC_TYPE: 0 | HEVC_ENC_TYPE: 2( DEFAULT: 0 )" ,
	*/
};

int i_main_width = DEFAULT_MAIN_WIDTH;                                                             //��ͨ��������
int i_main_height = DEFAULT_MAIN_HEIGHT;
int i_sub_width = DEFAULT_SUB_WIDTH;                                                               //��ͨ���ֱ���
int i_sub_height = DEFAULT_SUB_HEIGHT;
int i_main_kbps = DEFAULT_MAIN_KBPS;                                                               //����
int i_sub_kbps = DEFAULT_SUB_KBPS;
int i_main_fps = DEFAULT_MAIN_FPS;                                                                 //֡��
int i_sub_fps = DEFAULT_SUB_FPS;
int i_main_mode = DEFAULT_MAIN_MODE;
int i_sub_mode = DEFAULT_SUB_MODE;
int i_main_type = DEFAULT_MAIN_TYPE;
int i_sub_type = DEFAULT_SUB_TYPE;
char *pc_main_name = DEFAULT_MAIN_SUFFIX;
char *pc_sub_name = DEFAULT_SUB_SUFFIX;
int i_gop = DEFAULT_GOP;                                                                           //I֡�����
int i_minqp = DEFAULT_MINQP;                                                                       //ѹ���ʷ�Χ
int i_maxqp = DEFAULT_MAXQP;
char *pc_prog_name = NULL ;

static int run_flag = AK_FALSE;
void *vi_handle;

/**
* @brief   initialize the video input handle
* @param   no
* @return  the video input handle
*/
static void *ak_rtsp_vi_init(void)
{
	/* match sensor */
	if (ak_vi_match_sensor(FIRST_PATH) < 0) {
		ak_print_error_ex("match sensor failed\n");
		return NULL;
	}

	/* open device */
	void *handle = ak_vi_open(VIDEO_DEV0);
	if (handle == NULL) {
		ak_print_error_ex("vi open failed\n");
		return NULL;
	}

	/* get camera resolution */
	struct video_resolution resolution = {0};
	if (ak_vi_get_sensor_resolution(handle, &resolution)) {
		ak_print_error_ex("get sensor resolution failed\n");
		ak_vi_close(handle);
		return NULL;
	} else
		ak_print_normal("sensor resolution height:%d, width:%d.\n",
				resolution.height, resolution.width);

	/* set crop information */
	struct video_channel_attr attr;
	memset(&attr, 0, sizeof(struct video_channel_attr));

	//set default crop
	attr.crop.left = 0;
	attr.crop.top = 0;
	attr.crop.width = resolution.width;
	attr.crop.height = resolution.height;

	//set channel default pixel
	attr.res[VIDEO_CHN_MAIN].width = i_main_width;
	attr.res[VIDEO_CHN_MAIN].height = i_main_height;
	attr.res[VIDEO_CHN_MAIN].max_width = 640;
	attr.res[VIDEO_CHN_MAIN].max_height = 480;

	attr.res[VIDEO_CHN_SUB].width = i_sub_width;
	attr.res[VIDEO_CHN_SUB].height= i_sub_height;
	attr.res[VIDEO_CHN_SUB].max_width = 640;
	attr.res[VIDEO_CHN_SUB].max_height = 480;

	if (ak_vi_set_channel_attr(handle, &attr)) {
		ak_print_error_ex("set channel attribute failed\n");
		ak_vi_close(handle);
		return NULL;
	}
	ak_print_notice_ex("start capture ...\n");
	if(ak_vi_capture_on(handle)) {
		ak_print_error_ex("start capture failed\n");
		ak_vi_close(handle);
		return NULL;
	}

	return handle;
}

static int help_hint(void)                                                                          //����option_long��ac_option_hint��ӡ������Ϣ
{
	int i ;
	printf( "%s\n" , pc_prog_name ) ;
	for( i = 0 ; i < sizeof( option_long ) / sizeof( struct option ) ; i ++ ) {
		printf( "\t--%-16s -%c %s\n" , option_long[ i ].name , option_long[ i ].val , ac_option_hint[ i ] ) ;
	}
	printf( "\n\n" ) ;
	return 0 ;
}

static void process_signal(unsigned int sig, siginfo_t *si, void *ptr)
{
	system("rm -f /tmp/core_*");

	ak_backtrace(sig, si, ptr);
	run_flag = AK_FALSE;
}

static int register_signal(void)
{
	struct sigaction s;

	s.sa_flags = SA_SIGINFO;
	s.sa_sigaction = (void *)process_signal;

	/* register signals that we should handle */
	sigaction(SIGSEGV, &s, NULL);
	sigaction(SIGINT, &s, NULL);
	sigaction(SIGTERM, &s, NULL);
	sigaction(SIGUSR1, &s, NULL);
	sigaction(SIGUSR2, &s, NULL);
	sigaction(SIGALRM, &s, NULL);
	sigaction(SIGHUP, &s, NULL);
	sigaction(SIGPIPE, &s, NULL);

	signal(SIGCHLD, SIG_IGN);

	return 0;
}

static int camera_set_ir(int value, char *name)
{
	char cmd[STRING_LEN];
	char result[STRING_LEN];

	memset(result, '\0', STRING_LEN);
	sprintf(cmd, "echo %d > %s", value, name);
	system(cmd);

	return 0;
}


/**
 * ak_misc_set_video_day_night: set video day or night mode, according to IR value
 * @vi_handle: opened vi handle
 * @ir_val: IR value, [0, 1]
 * @day_level: day control level, [1, 4]
 * return: 0 success, -1 failed
 */
int ak_misc_set_video_day_night(void *vi_handle, int ir_val, int day_level)
{
	if (!vi_handle) {
		return AK_FAILED;
	}

	int day_val = 0;
	int ir_switch_val = 0;

	switch (day_level) {
	case DAY_LEVEL_HH:
		ir_switch_val = ir_val;
		day_val = ir_val;
		break;
	case DAY_LEVEL_HL:
		ir_switch_val = !ir_val;
		day_val = ir_val;
		break;
	case DAY_LEVEL_LH:
		ir_switch_val = !ir_val;
		day_val = !ir_val;
		break;
	case DAY_LEVEL_LL:
		ir_switch_val = ir_val;
		day_val = !ir_val;
		break;
	default:
		return AK_FAILED;
	}

	int ret = AK_FAILED;
	if (day_val) {
		ak_print_notice("now set to day\n");
		camera_set_ir(1, IRCUT_A_FILE_NAME);			
		ret = ak_vi_switch_mode(vi_handle, VI_MODE_DAY);
		camera_set_ir(!ir_val, IRLED_FILE_NAME);
	} else {
		ak_print_notice("now set to night\n");
		camera_set_ir(!ir_val, IRLED_FILE_NAME);
		ret = ak_vi_switch_mode(vi_handle, VI_MODE_NIGHT);
		camera_set_ir(0, IRCUT_A_FILE_NAME);	
	}

	ak_sleep_ms(300);
	/* to notify av mode to modify gop */


	return ret;
}


static void *photosensitive_switch_th_ex(void *arg)
{
	long int tid = ak_thread_get_tid();
	int ir_val = 0;

	ak_print_normal_ex("Thread start, id: %ld\n", tid);
	ak_thread_set_name("PS_switch");

	misc_ctrl.thread_run = AK_TRUE;
	/* get ir state and switch day-night */
	while (misc_ctrl.thread_run) {		
		//ak_print_normal_ex("misc_ctrl.cur_set_mode=%d\n", misc_ctrl.cur_set_mode);
		if (misc_ctrl.cur_set_mode != SET_AUTO_MODE)
			break;

		ir_val = ak_drv_ir_get_input_level();
		
		if (ir_val != -1 && misc_ctrl.pre_status != ir_val) {
	        ak_print_notice("prev_state=%d, ir_val=%d\n",
		        misc_ctrl.pre_status, ir_val);
			ak_misc_set_video_day_night(vi_handle, !ir_val,
			    DAY_LEVEL_HH);
			misc_ctrl.pre_status = ir_val;
		}
		
		ak_sleep_ms(5000);
	}

	ak_print_normal_ex("Thread exit, id: %ld\n", tid);
	ak_thread_exit();
	return NULL;
}

int ak_misc_start_photosensitive_switch_ex(enum ak_photosensitive_mode ps_mode, 
							 enum day_night_switch_mode day_night_mode)
{

	if (misc_ctrl.ircut_run_flag) {
		ak_print_error_ex("misc already start\n");
		return AK_SUCCESS;
	}
	misc_ctrl.vi_handle = ak_vi_get_handle(VIDEO_DEV0);
	misc_ctrl.ircut_run_flag = AK_TRUE;
	
	misc_ctrl.cur_set_mode = day_night_mode;
	misc_ctrl.ps_mode = ps_mode;
	misc_ctrl.pre_status = -1;

	int ret = AK_SUCCESS;
	
		
		misc_ctrl.ps_fun_thread = photosensitive_switch_th_ex;
		
		ret = ak_thread_create(&misc_ctrl.ircut_tid, misc_ctrl.ps_fun_thread,
			NULL, 100 *1024, -1);
	
	return ret;
}





/* -------------------------------------------------------------------------
 * Day/night bridge for this AK3918 board.
 *
 * Stock photosensitive code expects /sys/user-gpio/gpio-ircut_a, gpio-ircut_b
 * and IR_LED which do not exist here, so ak_drv_ir_get_input_level() always
 * returns "not inited".  onvifd owns the real GPIOs (IR-cut GPIO10/11 pulse,
 * IR LED GPIO58, white LED GPIO51), configuration and the web UI.  This
 * thread only:
 *   - listens on 127.0.0.1:8556 for "MODE 1" (day) / "MODE 0" (night) and
 *     calls ak_vi_switch_mode() on the VI handle;
 *   - polls the ISP AE run info once per second and reports it over loopback
 *     UDP to onvifd as "LUMI <avg> <comp> <dark> <exp> <ag> <dg> <ispdg>"
 *     (optional luminance-based auto day/night).
 *
 * Env: DN_CMD_PORT(8556), DN_UDP_ADDR(127.0.0.1), DN_SEND_PORT(8555).
 * ------------------------------------------------------------------------- */
#define DN_CMD_PORT_DEFAULT  8556
#define DN_SEND_PORT_DEFAULT 8555

static volatile int dn_run = 0;
static pthread_t dn_tid;
static int dn_tid_valid = 0;

/* Helpers defined in the motion-detection section below. */
static int md_env_int(const char *name, int def);
static unsigned long long md_now_ms(void);

static void *dn_thread_func(void *arg)
{
    struct vpss_isp_ae_run_info ae;
    struct sockaddr_in dest, cmd_addr;
    int tx_fd = -1, rx_fd = -1;
    const char *host = getenv("DN_UDP_ADDR");
    int send_port = md_env_int("DN_SEND_PORT", DN_SEND_PORT_DEFAULT);
    int cmd_port = md_env_int("DN_CMD_PORT", DN_CMD_PORT_DEFAULT);
    int current_mode = -1;      /* -1 unknown, 1 day, 0 night */
    int ae_fail_logged = 0;
    unsigned long long last_ae_log = 0;
    (void)arg;

    if (!host || !*host) host = "127.0.0.1";
    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_port = htons((unsigned short)send_port);
    if (inet_pton(AF_INET, host, &dest.sin_addr) != 1) {
        fprintf(stderr, "[DN] bad DN_UDP_ADDR '%s'\n", host);
        fflush(stderr);
        return NULL;
    }

    tx_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (tx_fd >= 0) {
        int fl = fcntl(tx_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(tx_fd, F_SETFL, fl | O_NONBLOCK);
    }

    rx_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (rx_fd >= 0) {
        int fl = fcntl(rx_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(rx_fd, F_SETFL, fl | O_NONBLOCK);
        memset(&cmd_addr, 0, sizeof(cmd_addr));
        cmd_addr.sin_family = AF_INET;
        cmd_addr.sin_port = htons((unsigned short)cmd_port);
        cmd_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(rx_fd, (struct sockaddr *)&cmd_addr, sizeof(cmd_addr)) < 0) {
            fprintf(stderr, "[DN] bind cmd udp 127.0.0.1:%d failed: %s\n",
                    cmd_port, strerror(errno));
            fflush(stderr);
            close(rx_fd);
            rx_fd = -1;
        }
    }

    fprintf(stderr, "[DN] bridge start: LUMI -> %s:%d, MODE commands on 127.0.0.1:%d\n",
            host, send_port, cmd_port);
    fflush(stderr);

    while (dn_run) {
        fd_set rfds;
        struct timeval tv;
        int ret;

        FD_ZERO(&rfds);
        if (rx_fd >= 0) FD_SET(rx_fd, &rfds);
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        ret = select(rx_fd + 1, &rfds, NULL, NULL, &tv);

        if (ret > 0 && rx_fd >= 0 && FD_ISSET(rx_fd, &rfds)) {
            /* Drain all queued commands (non-blocking socket). */
            for (;;) {
                char cbuf[160];
                ssize_t n = recvfrom(rx_fd, cbuf, sizeof(cbuf) - 1, 0, NULL, NULL);
                char *p;
                if (n <= 0) break;
                cbuf[n] = 0;
                p = cbuf;
                while (*p && isspace((unsigned char)*p)) p++;
                if (strncmp(p, "MODE", 4) == 0) {
                    int want = -1;
                    p += 4;
                    while (*p && isspace((unsigned char)*p)) p++;
                    if (*p == '1' || strncasecmp(p, "DAY", 3) == 0) want = 1;
                    else if (*p == '0' || strncasecmp(p, "NIGHT", 5) == 0) want = 0;
                    if (want >= 0 && want != current_mode) {
                        enum video_daynight_mode m = want ? VI_MODE_DAY : VI_MODE_NIGHT;
                        int mret = ak_vi_switch_mode(vi_handle, m);
                        fprintf(stderr, "[DN] ISP switch -> %s ret=%d\n",
                                want ? "DAY" : "NIGHT", mret);
                        fflush(stderr);
                        if (mret == 0) current_mode = want;
                    }
                }
            }
        } else if (ret < 0 && errno != EINTR) {
            ak_sleep_ms(200);
        }

        if (tx_fd >= 0) {
            memset(&ae, 0, sizeof(ae));
            ret = ak_vpss_isp_get_ae_run_info(vi_handle, &ae);
            if (ret == 0) {
                char sbuf[192];
                int n = snprintf(sbuf, sizeof(sbuf),
                    "LUMI %u %u %u %ld %ld %ld %ld\n",
                    (unsigned)ae.current_calc_avg_lumi,
                    (unsigned)ae.current_calc_avg_compensation_lumi,
                    (unsigned)ae.current_darked_flag,
                    (long)ae.current_exp_time,
                    (long)ae.current_a_gain,
                    (long)ae.current_d_gain,
                    (long)ae.current_isp_d_gain);
                if (n > 0)
                    (void)sendto(tx_fd, sbuf, (size_t)n, 0,
                                 (struct sockaddr *)&dest, sizeof(dest));
                ae_fail_logged = 0;
                {
                    unsigned long long now = md_now_ms();
                    if (now - last_ae_log >= 5000ULL) {
                        fprintf(stderr, "[AE] avg=%u comp=%u dark=%u exp=%ld "
                                "again=%ld dgain=%ld ispgain=%ld\n",
                                (unsigned)ae.current_calc_avg_lumi,
                                (unsigned)ae.current_calc_avg_compensation_lumi,
                                (unsigned)ae.current_darked_flag,
                                (long)ae.current_exp_time,
                                (long)ae.current_a_gain,
                                (long)ae.current_d_gain,
                                (long)ae.current_isp_d_gain);
                        fflush(stderr);
                        last_ae_log = now;
                    }
                }
            } else if (!ae_fail_logged) {
                fprintf(stderr, "[DN] AE info unavailable ret=%d\n", ret);
                fflush(stderr);
                ae_fail_logged = 1;
            }
        }
    }

    if (tx_fd >= 0) close(tx_fd);
    if (rx_fd >= 0) close(rx_fd);
    return NULL;
}

static void dn_start(void)
{
    dn_run = 1;
    if (pthread_create(&dn_tid, NULL, dn_thread_func, NULL) == 0)
        dn_tid_valid = 1;
    else {
        dn_run = 0;
        fprintf(stderr, "[DN] pthread_create failed\n");
        fflush(stderr);
    }
}

static void dn_stop(void)
{
    if (dn_tid_valid) {
        dn_run = 0;
        pthread_join(dn_tid, NULL);
        dn_tid_valid = 0;
    }
}

static void init_other_platform(void)
{
    /* Stock photosensitive thread is disabled: its sysfs paths are absent on
     * this board.  onvifd drives real GPIOs and sends MODE commands here. */
    dn_start();
}

/* -------------------------------------------------------------------------
 * Camera-side motion detection bridge.
 * Uses stock libmpi_md.so (VPSS hardware MD) on the RTSP process's VI handle
 * and sends state transitions/heartbeats over loopback UDP to onvifd.
 * Env: MD_ENABLE(1), MD_FPS(5), MD_SENS(50), MD_HOLD_MS(5000),
 *      MD_START_DELAY_MS(5000), MD_UDP_ADDR(127.0.0.1), MD_UDP_PORT(8555)
 * ------------------------------------------------------------------------- */
static volatile int md_run = 0;
static pthread_t md_tid;
static int md_tid_valid = 0;
static int md_sock = -1;
static struct sockaddr_in md_dest;
static int md_cfg_fps = 5;
static int md_cfg_sens = 50;
static int md_cfg_hold_ms = 5000;
static int md_cfg_start_delay_ms = 5000;

static int md_env_int(const char *name, int def)
{
    const char *v = getenv(name);
    if (!v || !*v) return def;
    return atoi(v);
}

static unsigned long long md_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (unsigned long long)ts.tv_sec * 1000ULL +
               (unsigned long long)(ts.tv_nsec / 1000000L);
    {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        return (unsigned long long)tv.tv_sec * 1000ULL +
               (unsigned long long)(tv.tv_usec / 1000L);
    }
}

static void md_send_state(int state, unsigned int event_id)
{
    char buf[96];
    int n;
    if (md_sock < 0) return;
    n = snprintf(buf, sizeof(buf), "MOTION %d %u\n", state ? 1 : 0, event_id);
    if (n > 0)
        (void)sendto(md_sock, buf, (size_t)n, 0,
                     (struct sockaddr *)&md_dest, sizeof(md_dest));
}

static void md_open_socket(void)
{
    const char *addr = getenv("MD_UDP_ADDR");
    int port = md_env_int("MD_UDP_PORT", 8555);
    int flags;
    if (!addr || !*addr) addr = "127.0.0.1";
    memset(&md_dest, 0, sizeof(md_dest));
    md_dest.sin_family = AF_INET;
    md_dest.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, addr, &md_dest.sin_addr) != 1) {
        fprintf(stderr, "[MD] bad MD_UDP_ADDR '%s'\n", addr);
        return;
    }
    md_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (md_sock < 0) {
        fprintf(stderr, "[MD] socket failed: %s\n", strerror(errno));
        return;
    }
    flags = fcntl(md_sock, F_GETFL, 0);
    if (flags >= 0) fcntl(md_sock, F_SETFL, flags | O_NONBLOCK);
}

static void *md_thread_func(void *arg)
{
    unsigned int event_id = 0;
    int active = 0;
    int ret, err_count = 0;
    unsigned long long t0, last_hb, last_trigger = 0;
    (void)arg;

    fprintf(stderr, "[MD] init: fps=%d sens=%d hold=%dms start_delay=%dms\n",
            md_cfg_fps, md_cfg_sens, md_cfg_hold_ms, md_cfg_start_delay_ms);
    fflush(stderr);
    ret = ak_md_init(vi_handle);
    if (ret != 0) {
        fprintf(stderr, "[MD] ak_md_init failed ret=%d\n", ret);
        fflush(stderr);
        return NULL;
    }
    ak_md_set_fps(md_cfg_fps);
    ak_md_set_global_sensitivity(md_cfg_sens);
    fprintf(stderr, "[MD] version=%s; waiting %dms before enable\n",
            ak_md_get_version(), md_cfg_start_delay_ms);
    fflush(stderr);

    t0 = md_now_ms();
    last_hb = t0;
    md_send_state(0, event_id);
    while (md_run && (md_now_ms() - t0) < (unsigned long long)md_cfg_start_delay_ms) {
        if (md_now_ms() - last_hb >= 1000ULL) {
            md_send_state(0, event_id);
            last_hb = md_now_ms();
        }
        ak_sleep_ms(100);
    }
    if (!md_run) {
        ak_md_destroy();
        return NULL;
    }
    ret = ak_md_enable(1);
    if (ret != 0) {
        fprintf(stderr, "[MD] ak_md_enable(1) failed ret=%d\n", ret);
        fflush(stderr);
        ak_md_destroy();
        return NULL;
    }
    fprintf(stderr, "[MD] enabled\n");
    fflush(stderr);
    last_hb = md_now_ms();

    while (md_run) {
        int md_sec = 0;
        char area[64];
        unsigned long long call_t, now;
        memset(area, 0, sizeof(area));
        call_t = md_now_ms();
        ret = ak_md_get_result(&md_sec, area, 200);
        now = md_now_ms();
        if (ret == 1) {
            err_count = 0;
            if (!active) {
                active = 1;
                event_id++;
                fprintf(stderr, "[MD] motion ON event=%u t=%llums\n",
                        event_id, now - t0);
                fflush(stderr);
                md_send_state(1, event_id);
                last_hb = now;
            }
            last_trigger = now;
        } else if (ret < 0) {
            err_count++;
            if (err_count <= 3 || (err_count % 100) == 0) {
                fprintf(stderr, "[MD] ak_md_get_result error ret=%d count=%d\n",
                        ret, err_count);
                fflush(stderr);
            }
            if (now - call_t < 50ULL) ak_sleep_ms(250);
        } else {
            err_count = 0;
            if (now - call_t < 10ULL) ak_sleep_ms(50);
        }
        if (active && (now - last_trigger) >= (unsigned long long)md_cfg_hold_ms) {
            active = 0;
            event_id++;
            fprintf(stderr, "[MD] motion OFF event=%u t=%llums\n",
                    event_id, now - t0);
            fflush(stderr);
            md_send_state(0, event_id);
            last_hb = now;
        }
        if (now - last_hb >= 1000ULL) {
            md_send_state(active, event_id);
            last_hb = now;
        }
    }
    fprintf(stderr, "[MD] stopping\n");
    fflush(stderr);
    md_send_state(0, ++event_id);
    ak_md_enable(0);
    ak_md_destroy();
    return NULL;
}

static void md_start(void)
{
    if (md_env_int("MD_ENABLE", 1) == 0) {
        fprintf(stderr, "[MD] disabled by MD_ENABLE=0\n");
        return;
    }
    md_cfg_fps = md_env_int("MD_FPS", 5);
    md_cfg_sens = md_env_int("MD_SENS", 50);
    md_cfg_hold_ms = md_env_int("MD_HOLD_MS", 5000);
    md_cfg_start_delay_ms = md_env_int("MD_START_DELAY_MS", 5000);
    if (md_cfg_fps < 1) md_cfg_fps = 1;
    if (md_cfg_fps > 15) md_cfg_fps = 15;
    if (md_cfg_sens < 1) md_cfg_sens = 1;
    if (md_cfg_sens > 100) md_cfg_sens = 100;
    if (md_cfg_hold_ms < 500) md_cfg_hold_ms = 500;
    if (md_cfg_start_delay_ms < 0) md_cfg_start_delay_ms = 0;
    md_open_socket();
    md_run = 1;
    if (pthread_create(&md_tid, NULL, md_thread_func, NULL) != 0) {
        fprintf(stderr, "[MD] pthread_create failed\n");
        md_run = 0;
        md_tid_valid = 0;
        if (md_sock >= 0) { close(md_sock); md_sock = -1; }
    } else {
        md_tid_valid = 1;
    }
}

static void md_stop(void)
{
    if (md_tid_valid) {
        md_run = 0;
        pthread_join(md_tid, NULL);
        md_tid_valid = 0;
    }
    if (md_sock >= 0) { close(md_sock); md_sock = -1; }
}

/**
 * ak_rtsp_demo
 * input url and connect at client tool,such as: "rtsp://192.168.1.119:554/720p"
 * return: void
 */
int main(int argc, char **argv)
{
	int ret , i_option ;
	

	pc_prog_name = argv[ 0 ] ;

	register_signal();

	while( ( i_option = getopt_long( argc , argv , "ha:b:c:d:e:f:g:i:j:k:l:m:n:o:p:q:r:" , option_long , NULL ) ) != -1 ) {
		switch( i_option ) {
			case 'h' :
				help_hint( ) ;
				return 0 ;
			case 'a' :
				i_main_width = atoi( optarg ) ;
				break;
			case 'b' :
				i_main_height = atoi( optarg ) ;
				break;
			case 'c' :
				i_sub_width = atoi( optarg ) ;
				break;
			case 'd' :
				i_sub_height = atoi( optarg ) ;
				break;
			case 'e' :
				i_main_kbps = atoi( optarg ) ;
				break;
			case 'f' :
				i_sub_kbps = atoi( optarg ) ;
				break;
			case 'g' :
				i_main_fps = atoi( optarg ) ;
				break;
			case 'i' :
				i_sub_fps = atoi( optarg ) ;
				break;
			case 'j' :
				i_main_mode = atoi( optarg ) ;
				break;
			case 'k' :
				i_sub_mode = atoi( optarg ) ;
				break;
			case 'l' :
				i_main_type = atoi( optarg ) ;
				break;
			case 'm' :
				i_sub_type = atoi( optarg ) ;
				break;
			case 'n' :
				pc_main_name = optarg ;
				break;
			case 'o' :
				pc_sub_name = optarg ;
				break;
			case 'p' :
				i_gop = atoi( optarg ) ;
				break;
			case 'q' :
				i_minqp = atoi( optarg ) ;
				break;
			case 'r' :
				i_maxqp = atoi( optarg ) ;
				break;
		}
	}

	signal(SIGPIPE, SIG_IGN);

	/* init camera*/
	vi_handle = ak_rtsp_vi_init();
	if(vi_handle == NULL) {
		ak_print_error("vi init fail\n");
		return -1;
	}
	ak_print_notice("vi init ok\n");

	struct rtsp_param param = {{{0}}};

	/* main channel config */
	param.rtsp_chn[0].current_channel = 0;
	param.rtsp_chn[0].width 	= i_main_width;
	param.rtsp_chn[0].height 	= i_main_height;

	param.rtsp_chn[0].fps 	 	= i_main_fps;
	param.rtsp_chn[0].max_kbps 	= i_main_kbps;
	param.rtsp_chn[0].min_qp	= i_minqp;
	param.rtsp_chn[0].max_qp 	= i_maxqp;
	param.rtsp_chn[0].gop_len	= i_gop;

	param.rtsp_chn[0].video_enc_type = i_main_type;
	param.rtsp_chn[0].video_br_mode  = i_main_mode;

	param.rtsp_chn[0].vi_handle = vi_handle;
	strcpy(param.rtsp_chn[0].suffix_name, "vs0");

	/* main channel config */
	param.rtsp_chn[1].current_channel = 1;
	param.rtsp_chn[1].width 	= i_sub_width;
	param.rtsp_chn[1].height 	= i_sub_height;

	param.rtsp_chn[1].fps 	 	= i_sub_fps;
	param.rtsp_chn[1].max_kbps 	= i_sub_kbps;
	param.rtsp_chn[1].min_qp	= i_minqp;
	param.rtsp_chn[1].max_qp 	= i_maxqp;
	param.rtsp_chn[1].gop_len	= i_gop;

	param.rtsp_chn[1].video_enc_type = i_sub_type;
	param.rtsp_chn[1].video_br_mode  = i_sub_mode;

	param.rtsp_chn[1].vi_handle = vi_handle;
	strcpy(param.rtsp_chn[1].suffix_name, "vs1");



	/* init rtsp */
	ret = ak_rtsp_init(&param);
	ak_print_notice("init rtsp, ret: %d\n", ret);
	if (ret) {
		ak_print_error_ex("\n\t---- init rtsp failed ---- !\n");
		return -1;
	}
	/* start rtsp service */
	ak_rtsp_start(VIDEO_CHN_MAIN);
	ak_rtsp_start(VIDEO_CHN_SUB);

	init_other_platform();

	run_flag = AK_TRUE;
	md_start();

	while (run_flag) {
		ak_sleep_ms(1000);
	}
	md_stop();
	dn_stop();
	ak_rtsp_stop(VIDEO_CHN_MAIN);
	ak_rtsp_stop(VIDEO_CHN_SUB);

	ak_rtsp_exit();

	return 0;
}
