#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <stdio.h>
#include "storage.h"

LOG_MODULE_REGISTER(storage_service);

#define LOG_FILE_PATH "/lfs/travel.csv"

/*
 * Support both NCS Partition Manager (`littlefs_storage`) and standard Zephyr
 * Devicetree fixed-partitions (`storage_partition` / `storage`).
 */
#if defined(CONFIG_FILE_SYSTEM_LITTLEFS) && FIXED_PARTITION_EXISTS(littlefs_storage)
#define HAS_LFS_PARTITION 1
#define LFS_PARTITION_ID  FIXED_PARTITION_ID(littlefs_storage)
#elif defined(CONFIG_FILE_SYSTEM_LITTLEFS) && FIXED_PARTITION_EXISTS(storage_partition)
#define HAS_LFS_PARTITION 1
#define LFS_PARTITION_ID  FIXED_PARTITION_ID(storage_partition)
#elif defined(CONFIG_FILE_SYSTEM_LITTLEFS) && DT_HAS_FIXED_PARTITION_LABEL(storage)
#define HAS_LFS_PARTITION 1
#define LFS_PARTITION_ID  FLASH_AREA_ID(storage)
#else
#define HAS_LFS_PARTITION 0
#endif

#if HAS_LFS_PARTITION
#include <zephyr/fs/littlefs.h>

FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(lfs_config);
static struct fs_mount_t travel_lfs_mount = {
    .type = FS_LITTLEFS,
    .fs_data = &lfs_config,
    .storage_dev = (void *)LFS_PARTITION_ID,
    .mnt_point = "/lfs",
};
#endif

static bool fs_ready = false;

int storage_init(void)
{
    if (fs_ready) {
        return 0;
    }

#if HAS_LFS_PARTITION
    int err = fs_mount(&travel_lfs_mount);
    if (err < 0 && err != -EALREADY) {
        LOG_ERR("Failed to mount LittleFS at %s (err: %d)", travel_lfs_mount.mnt_point, err);
        return err;
    }
    LOG_INF("LittleFS mounted at %s (partition id %u)",
            travel_lfs_mount.mnt_point, (unsigned int)LFS_PARTITION_ID);
    fs_ready = true;
#else
    LOG_WRN("No LittleFS flash partition available; using console telemetry log fallback.");
    fs_ready = true;
#endif
    return 0;
}

int storage_log_travel_entry(const struct travel_entry *entry)
{
    if (!entry) {
        return -EINVAL;
    }
    if (!fs_ready) {
        LOG_ERR("Storage service not initialized");
        return -ENODEV;
    }

#if HAS_LFS_PARTITION
    struct fs_file_t file;
    fs_file_t_init(&file);

    int err = fs_open(&file, LOG_FILE_PATH, FS_O_CREATE | FS_O_APPEND | FS_O_WRITE);
    if (err < 0) {
        LOG_ERR("Failed to open %s (err: %d)", LOG_FILE_PATH, err);
        return err;
    }

    char csv_buf[192];
    int len = snprintf(csv_buf, sizeof(csv_buf),
                       "%u,%.6f,%.6f,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%.2f\n",
                       entry->timestamp, entry->latitude, entry->longitude,
                       (double)entry->altitude, (double)entry->speed,
                       (double)entry->roll, (double)entry->pitch,
                       (double)entry->yaw, entry->satellites, (double)entry->hdop);
    if (len < 0) {
        (void)fs_close(&file);
        return -EINVAL;
    }
    if ((size_t)len >= sizeof(csv_buf)) {
        len = (int)(sizeof(csv_buf) - 1U);
    }

    ssize_t written = fs_write(&file, csv_buf, (size_t)len);
    int close_err = fs_close(&file);
    if (written < 0) {
        LOG_ERR("Failed to write %s (err: %d)", LOG_FILE_PATH, (int)written);
        return (int)written;
    }
    if (close_err < 0) {
        return close_err;
    }
#else
    LOG_INF("[FLASH SIM] TS:%u LAT:%.6f LON:%.6f ALT:%.2f SPD:%.2f R:%.2f P:%.2f Y:%.2f SATS:%u HDOP:%.2f",
            entry->timestamp, entry->latitude, entry->longitude,
            (double)entry->altitude, (double)entry->speed,
            (double)entry->roll, (double)entry->pitch,
            (double)entry->yaw, entry->satellites, (double)entry->hdop);
#endif

    return 0;
}
