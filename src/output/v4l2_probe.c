#define _GNU_SOURCE

#include "tdc/outputs.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static bool read_small_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ssize_t n = read(fd, buf, cap - 1u);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
        buf[--n] = '\0';
    }
    return true;
}

static bool is_v4l2loopback_sysfs_node(const char *video_name)
{
    /* Only inspect sysfs metadata first so we NEVER open physical webcam /dev/video* nodes. */
    char path[256];
    char link_target[256];
    int n = snprintf(path, sizeof(path), "/sys/class/video4linux/%s", video_name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    ssize_t len = readlink(path, link_target, sizeof(link_target) - 1u);
    if (len <= 0) {
        return false;
    }
    link_target[len] = '\0';
    return strstr(link_target, "/virtual/video4linux/") != NULL;
}

static bool check_module_available(void)
{
    struct utsname u;
    if (uname(&u) != 0) {
        return false;
    }
    char path[512];
    int n = snprintf(path, sizeof(path), "/lib/modules/%s/modules.dep", u.release);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        return false;
    }
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strstr(line, "v4l2loopback.ko") != NULL) {
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

TdcError tdc_v4l2_probe_inventory(TdcV4l2Inventory *out_inventory)
{
    if (out_inventory == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_inventory, 0, sizeof(*out_inventory));

    struct stat st;
    out_inventory->module_loaded = (stat("/sys/module/v4l2loopback", &st) == 0);
    out_inventory->module_available = out_inventory->module_loaded || check_module_available();

    uint32_t max_video_nr = 9u; /* Suggest >= 10 by default */
    DIR *dir = opendir("/sys/class/video4linux");
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strncmp(ent->d_name, "video", 5) != 0 || !isdigit((unsigned char)ent->d_name[5])) {
                continue;
            }
            unsigned long nr = strtoul(ent->d_name + 5, NULL, 10);
            if (nr > max_video_nr && nr < 64u) {
                max_video_nr = (uint32_t)nr;
            }

            if (!is_v4l2loopback_sysfs_node(ent->d_name)) {
                continue;
            }
            if (out_inventory->count >= TDC_MAX_V4L2_DEVICES) {
                continue;
            }

            TdcV4l2DeviceInfo *info = &out_inventory->devices[out_inventory->count];
            memset(info, 0, sizeof(*info));
            info->video_nr = (uint32_t)nr;
            (void)snprintf(info->path, sizeof(info->path), "/dev/video%u", info->video_nr);

            char name_path[300];
            if (snprintf(name_path, sizeof(name_path), "/sys/class/video4linux/video%u/name", info->video_nr) > 0) {
                if (!read_small_file(name_path, info->card_label, sizeof(info->card_label))) {
                    (void)snprintf(info->card_label, sizeof(info->card_label), "v4l2loopback (video%u)", info->video_nr);
                }
            }

            info->writable = (access(info->path, W_OK | R_OK) == 0);
            int fd = open(info->path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0) {
                struct v4l2_capability cap;
                memset(&cap, 0, sizeof(cap));
                if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
                    if (strncmp((const char *)cap.driver, "v4l2 loopback", 13) == 0) {
                        uint32_t dcaps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                             ? cap.device_caps
                                             : cap.capabilities;
                        info->busy = ((dcaps & V4L2_CAP_VIDEO_OUTPUT) == 0u);
                        out_inventory->count++;
                    }
                }
                close(fd);
            } else if (errno == EBUSY) {
                info->busy = true;
                out_inventory->count++;
            } else if (errno == EACCES) {
                info->writable = false;
                out_inventory->count++;
            }
        }
        closedir(dir);
    }

    out_inventory->suggested_video_nr = (max_video_nr < 10u) ? 10u : (max_video_nr + 1u);
    (void)snprintf(out_inventory->suggested_modprobe,
                   sizeof(out_inventory->suggested_modprobe),
                   "sudo modprobe v4l2loopback devices=1 video_nr=%u card_label=\"TuxDroid Camera\" exclusive_caps=1 max_buffers=2",
                   out_inventory->suggested_video_nr);
    return TDC_OK;
}
