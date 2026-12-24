/* Minimal test for Anyka stock libmpi_md.so hardware motion detection.
 * Build with Anyka 4.8.5 toolchain and run on camera with /tmp/isp/isp_sc1346.conf.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ak_common.h"
#include "ak_vi.h"
#include "ak_md.h"

int main(int argc, char **argv)
{
    int fps = argc > 1 ? atoi(argv[1]) : 5;
    int sens = argc > 2 ? atoi(argv[2]) : 50;
    int dur = argc > 3 ? atoi(argv[3]) : 60;
    const char *ispdir = argc > 4 ? argv[4] : "/tmp/isp/";

    printf("md_test start fps=%d sens=%d dur=%d isp=%s\n", fps, sens, dur, ispdir);
    printf("md_get_version=%s\n", ak_md_get_version());

    if (ak_vi_match_sensor(ispdir) < 0) {
        printf("ak_vi_match_sensor failed for %s\n", ispdir);
        return 1;
    }

    void *vi = ak_vi_open(VIDEO_DEV0);
    if (!vi) { printf("ak_vi_open failed\n"); return 1; }

    struct video_resolution res;
    memset(&res, 0, sizeof(res));
    if (ak_vi_get_sensor_resolution(vi, &res)) {
        printf("get_sensor_resolution failed\n");
    } else {
        printf("sensor res: %dx%d\n", res.width, res.height);
    }

    struct video_channel_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.crop.left = 0;
    attr.crop.top = 0;
    attr.crop.width = res.width;
    attr.crop.height = res.height;
    attr.res[VIDEO_CHN_MAIN].width = 1280;
    attr.res[VIDEO_CHN_MAIN].height = 720;
    attr.res[VIDEO_CHN_MAIN].max_width = 640;
    attr.res[VIDEO_CHN_MAIN].max_height = 480;
    attr.res[VIDEO_CHN_SUB].width = 640;
    attr.res[VIDEO_CHN_SUB].height = 480;
    attr.res[VIDEO_CHN_SUB].max_width = 640;
    attr.res[VIDEO_CHN_SUB].max_height = 480;

    if (ak_vi_set_channel_attr(vi, &attr))
        printf("set_channel_attr failed\n");
    if (ak_vi_capture_on(vi)) {
        printf("ak_vi_capture_on failed\n");
        ak_vi_close(vi);
        return 1;
    }

    int ret = ak_md_init(vi);
    printf("ak_md_init ret=%d\n", ret);
    if (ret == 0) {
        int old = -1, cur = -1;
        int hn = 0, vn = 0;
        ak_md_get_global_sensitivity(&old);
        printf("md default fps ret=%d sens=%d\n", ak_md_set_fps(fps), old);
        ak_md_get_fps(&cur);
        printf("md fps now=%d\n", cur);
        printf("set sens(%d) ret=%d\n", sens, ak_md_set_global_sensitivity(sens));
        ak_md_get_global_sensitivity(&cur);
        printf("md sens now=%d\n", cur);
        printf("dimension_max ret=%d h=%d v=%d\n", ak_md_get_dimension_max(&hn, &vn), hn, vn);
        printf("ak_md_enable(1) ret=%d\n", ak_md_enable(1));

        int triggered = 0, errors = 0;
        time_t start = time(NULL);
        char area[64];
        while (time(NULL) - start < dur) {
            int md_sec = 0;
            memset(area, 0, sizeof(area));
            ret = ak_md_get_result(&md_sec, area, 1000);
            if (ret == 1) {
                triggered++;
                printf("MOTION t=%ld md_sec=%d area=%d\n", (long)(time(NULL) - start), md_sec, area[0]);
            } else if (ret < 0) {
                errors++;
                if (errors <= 5)
                    printf("md_get_result err ret=%d t=%ld\n", ret, (long)(time(NULL) - start));
            }
            fflush(stdout);
        }
        printf("done: triggered=%d errors=%d\n", triggered, errors);
        ak_md_enable(0);
        ak_md_destroy();
    }

    ak_vi_close(vi);
    return 0;
}
