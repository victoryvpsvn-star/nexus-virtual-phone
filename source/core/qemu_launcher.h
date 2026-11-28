/*
 * Nexus - QEMU Launcher
 * Builds the real argv (disk image, virtio, localhost-only ports, QMP),
 * provisions qcow2 disks via qemu-img, detects install-vs-normal boot.
 */

#ifndef NEXUS_QEMU_LAUNCHER_H
#define NEXUS_QEMU_LAUNCHER_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"
#include "process_manager.h"

typedef struct {
    char instance_dir[NEXUS_MAX_PATH];  /* <data>/instances/<id>       */
    char disk_path[NEXUS_MAX_PATH];     /* instance_dir/disk.qcow2     */
    char pid_path[NEXUS_MAX_PATH];      /* instance_dir/qemu.pid       */
    char serial_log[NEXUS_MAX_PATH];    /* instance_dir/logs/serial.log*/
    char qemu_exe[NEXUS_MAX_PATH];      /* resolved qemu-system-x86_64 */
    char img_exe[NEXUS_MAX_PATH];       /* resolved qemu-img           */
} NxLaunchPaths;

/* Resolve standard paths for an instance id. 0 ok. */
int nx_launch_paths(int id, NxLaunchPaths *out);

/* Provision instance dir + sparse qcow2 (if missing) via qemu-img.
 * storage_gb from config. 0 ok, -1 qemu-img missing, -2 spawn failed,
 * -3 disk already exists and is invalid. */
int nx_launch_provision(const NxLaunchPaths *p, const NexusInstanceConfig *cfg);

/* Build the full QEMU argv (NULL-terminated array, caller frees with
 * nx_launch_free_argv). Slots for ports and paths come from store/engine.
 * install_boot: adds -cdrom <default_iso> -boot once=d (first install).
 * headless: -display none instead of -vnc (screendump still works).
 * Writes resolved exe into p->qemu_exe. Returns argv or NULL. */
char **nx_launch_build_argv(const NxLaunchPaths *p,
                            const NexusInstanceConfig *cfg,
                            int adb_port, int vnc_port, int qmp_port,
                            bool install_boot, const char *iso_path,
                            char mac_last[6]);

/* Free argv array. */
void nx_launch_free_argv(char **argv);

/* Run "qemu-img info <disk>" quickly: 1 = valid qcow2 exists, 0 = no disk,
 * -1 = tool missing. */
int nx_launch_disk_state(const NxLaunchPaths *p);

/* Environment doctor: qemu found? adb found? qemu-img found? virtualization
 * accel available (Linux /dev/kvm; Windows: try "qemu-system-x86_64.exe
 * -accel help" output contains whpx)? Writes human-readable multi-line
 * report. Returns bitmask: bit0 qemu, bit1 qemu-img, bit2 adb, bit3 accel. */
int nx_launch_doctor(char *report, int report_len);

#endif /* NEXUS_QEMU_LAUNCHER_H */
