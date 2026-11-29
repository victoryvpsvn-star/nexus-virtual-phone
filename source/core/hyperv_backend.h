/*
 * Nexus - Hyper-V Backend (v3)
 * Native Windows Hyper-V Android VMs: ZERO QEMU DOWNLOAD.
 *
 * Every Hyper-V operation runs through powershell.exe spawned with an
 * explicit argv array (CreateProcessW under the hood) - there is NO
 * system()/popen() and no shell in between. Dynamic values (VM names,
 * paths) are embedded as PowerShell single-quoted literals produced by
 * nx_hv_ps_escape(), so nothing can ever break out of the quoting.
 *
 * VM naming: all Nexus-owned VMs are named "NEXUS-<id>-<sanitized>" and
 * Nexus only ever mutates VMs with that prefix.
 *
 * Crash supervision contract (the "treo" glue): the Hyper-V worker
 * process (vmwp.exe, one per VM) is resolved after Start-VM and published
 * to the engine as the instance "pid". vmwp.exe dies whenever the VM
 * stops or crashes, so the existing pid-based watchdog detects Hyper-V
 * crashes with zero changes.
 *
 * Platform policy: the module COMPILES on Linux (pure helpers are unit
 * tested there), but every runtime call returns NX_HV_ERR_UNSUPPORTED.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#ifndef NEXUS_HYPERV_BACKEND_H
#define NEXUS_HYPERV_BACKEND_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

/* ------------------------------------------------------------------ */
/* Error codes (returned by every nx_hv_* runtime call)                */
/* ------------------------------------------------------------------ */

#define NX_HV_OK                0
#define NX_HV_ERR              -1   /* generic failure (err_out has text) */
#define NX_HV_ERR_UNSUPPORTED  -2   /* not Windows / no powershell       */
#define NX_HV_ERR_TIMEOUT      -3   /* powershell hung / op timed out    */
#define NX_HV_ERR_NOTFOUND     -4   /* VM / switch / object missing      */
#define NX_HV_ERR_ACCESS       -5   /* not elevated / Hyper-V denied     */

/* Hyper-V VM states (superset of what Get-VM reports; "Critical"
 * variants map to their base state). */
enum {
    NX_HV_STATE_UNKNOWN = 0,
    NX_HV_STATE_OFF,                 /* Off, OffCritical, Pausing? no: Off */
    NX_HV_STATE_STARTING,            /* Starting, Resuming                */
    NX_HV_STATE_RUNNING,             /* Running, RunningCritical          */
    NX_HV_STATE_PAUSED,              /* Paused (Suspend-VM)               */
    NX_HV_STATE_SAVED,               /* Saved (Save-VM)                   */
    NX_HV_STATE_STOPPING,            /* Stopping, Pausing, Saving         */
    NX_HV_STATE_OTHER
};

typedef struct {
    char     name[80];               /* VM name, "NEXUS-<id>-<name>"      */
    char     guid[48];               /* VMId GUID                         */
    int      state;                  /* NX_HV_STATE_*                     */
    uint64_t uptime_s;               /* UptimeTotalSeconds                */
    uint64_t mem_mb;                 /* MemoryAssigned                    */
    int      cpus;                   /* ProcessorCount                    */
} NxHvVmInfo;

/* ------------------------------------------------------------------ */
/* Pure helpers (work on every platform; unit tested)                  */
/* ------------------------------------------------------------------ */

/* Build the VM name for an instance: "NEXUS-<id>-<sanitized name>" where
 * sanitized keeps [A-Za-z0-9._-] and turns everything else (including
 * spaces) into '-'; truncated so the total never exceeds 79 chars and
 * never ends in '-'. Returns dst. */
const char *nx_hv_vm_name(char *dst, int dst_len, int id, const char *name);

/* Deterministic locally-administered unicast MAC from the instance id:
 * "02-50-4E-XX-XX-XX" (4E = 'N'). dst must hold >= 18 bytes. */
void nx_hv_mac_for(int id, char *dst17);

/* PowerShell single-quote-escaping: every ' becomes ''. Everything else
 * (including backslashes, $, %, ") is literal inside single quotes.
 * Returns bytes written or -1 when out_len too small. */
int nx_hv_ps_escape(const char *in, char *out, int out_len);

/* Map a Get-VM State string ("Running", "Off", "OffCritical", ...) to
 * NX_HV_STATE_*. Unknown -> NX_HV_STATE_OTHER. */
int nx_hv_state_from_str(const char *s);

/* Parse one "key1=v1|key2=v2|..." output line (values may be empty).
 * Returns 0 and fills out when found, -1 when key missing. */
int nx_hv_parse_kv(const char *line, const char *key, char *out, int out_len);

/* Parse "a.b.c.d/prefix" into the host uint32 (big-endian value) and the
 * scan range [first_host, last_host] suitable for ADB endpoint probing
 * (excludes network + broadcast). Returns 0 ok, -1 malformed. */
int nx_hv_subnet_range(const char *cidr, uint32_t *net_ip,
                       uint32_t *first_host, uint32_t *last_host);

/* ------------------------------------------------------------------ */
/* Environment (one cached powershell round-trip)                      */
/* ------------------------------------------------------------------ */

typedef struct {
    bool module_present;             /* Get-VM cmdlet importable          */
    bool hypervisor_present;         /* Win32_ComputerSystem.HypervisorPresent */
    bool vmms_running;               /* v3.4: Hyper-V VM Management svc   */
    bool is_admin;                   /* current token is elevated         */
    bool switch_present;             /* at least one VMSwitch exists      */
    bool is_windows_home;            /* edition contains "Home"           */
    char vmconnect[NEXUS_MAX_PATH];  /* resolved vmconnect.exe, "" if n/a */
    char ps_version[24];             /* PSVersion e.g. "5.1.19041.1"      */
} NxHvEnv;

/* v3.4: human-readable detail of the LAST failed PowerShell operation
 * (first meaningful stderr line, e.g. "New-VM : <reason>"). Returns ""
 * when the last operation succeeded or on non-Windows. Thread-safe. */
const char *nx_hv_last_error(void);

/* Probe the environment (powershell + file checks), cache it in-process
 * for HV_ENV_CACHE_MS. Always fills something (all-false on Linux).
 * Returns NX_HV_OK when module_present && hypervisor_present && is_admin,
 * else the most relevant error code (UNSUPPORTED / ACCESS / -1). */
int nx_hv_env_probe(NxHvEnv *out);

/* Human-readable multi-line report of the Hyper-V environment (used by
 * `nexus hyperv status` and folded into `nexus doctor` on Windows).
 * mask bits: 0x1 module, 0x2 hypervisor, 0x4 admin, 0x8 vmconnect,
 * 0x10 switch, 0x20 edition-ok, 0x40 powershell, 0x80 vmms-running. */
int nx_hv_doctor(char *report, int report_len);

/* Launch the elevated enablement (UAC): enables the Microsoft-Hyper-V
 * optional feature -All and sets hypervisorlaunchtype auto. out gets a
 * human summary ("accept the UAC prompt, then reboot"). 0 = elevation
 * was launched (not: finished). UNSUPPORTED on Linux, ACCESS when
 * Start-Process -Verb RunAs fails (UAC declined). */
int nx_hv_enable(char *out, int out_len);

/* ------------------------------------------------------------------ */
/* Virtual switch (once per host, cached in-process)                   */
/* ------------------------------------------------------------------ */

/* Pick "Default Switch" if present, else the first external switch, else
 * create an internal "NexusNAT" switch + NetNat. out_switch/veth receive
 * the switch name and the host vEthernet interface alias (used for IP
 * discovery). NX_HV_OK / errors above. */
int nx_hv_ensure_switch(char *switch_out, int switch_len,
                        char *veth_out, int veth_len);

/* ------------------------------------------------------------------ */
/* VM lifecycle                                                        */
/* ------------------------------------------------------------------ */

/* Provision a sparse dynamic VHDX (New-VHD). NX_HV_OK / errors. */
int nx_hv_provision_disk(const char *vhdx_path, int storage_gb);

/* 1 when a VM with that name exists (uses the state cache when fresh). */
int nx_hv_vm_exists(const char *vm_name);

/* Create the VM (Generation 1, BIOS boot: Android-x86 needs legacy boot)
 * and apply the performance profile ("mut" tuning):
 *   - fixed memory (DynamicMemoryEnabled $false - no ballooning jitter)
 *   - auto checkpoints OFF (Win10 1903+ perf killer), CheckpointType off
 *   - CPU RelativeWeight: eco 50, balanced/treo 100, performance 200
 *   - CPU Reserve %: performance 10, else 0
 *   - CompatibilityForMigrationEnabled $false (host CPU features exposed)
 *   - Set-VMVideo to the instance resolution (harmless on Gen1)
 *   - StaticMacAddress = nx_hv_mac_for(id)
 * guid_out receives the VMId. NX_HV_OK / errors. */
int nx_hv_vm_create(const char *vm_name, const char *vhdx_path,
                    const char *switch_name, int cpu, int ram_mb,
                    int width, int height, NexusPerfProfile profile,
                    char *guid_out, int guid_len);

/* Apply tuning to an EXISTING VM (same profile values as create; used
 * after config changes and to re-pin a VM adopted from an older build). */
int nx_hv_vm_tune(const char *vm_name, int cpu, int ram_mb,
                  int width, int height, NexusPerfProfile profile);

/* Pin the deterministic static MAC to the VM's network adapter (engine
 * derives it with nx_hv_mac_for(id) right after create). */
int nx_hv_set_static_mac(const char *vm_name, const char *mac);

/* Start the VM and resolve its vmwp.exe pid (the watchdog's liveness
 * handle). Retries the pid lookup for up to ~10 s after Start-VM.
 * *vmwp_pid_out receives 0 when it could not be resolved (engine falls
 * back to manager-pid + state cache). NX_HV_OK / errors. */
int nx_hv_vm_start(const char *vm_name, uint64_t *vmwp_pid_out);

/* Graceful stop (Stop-VM) with a timeout, then Turn-Off-VM enforcement.
 * NX_HV_OK / errors. */
int nx_hv_vm_stop(const char *vm_name, int timeout_s);

/* Immediate Turn-Off-VM. */
int nx_hv_vm_force_off(const char *vm_name);

/* Suspend-VM (pause) / Resume-VM (resume from pause). */
int nx_hv_vm_pause(const char *vm_name);
int nx_hv_vm_resume(const char *vm_name);

/* Save-VM (persist to disk, releases RAM) / Start-VM from saved. */
int nx_hv_vm_save(const char *vm_name);
int nx_hv_vm_restore(const char *vm_name, uint64_t *vmwp_pid_out);

/* Attach the install ISO to the VM DVD drive (Add- when absent, Set-
 * when present) and eject it again (-Path $null). */
int nx_hv_attach_iso(const char *vm_name, const char *iso_path);
int nx_hv_detach_iso(const char *vm_name);

/* ---- v3.2 snapshots (Checkpoints) ---------------------------------- */
/* Tag policy: [A-Za-z0-9._-]{1,32}, not starting with '-' (validated by
 * the engine via game_boost.h before any call lands here; the functions
 * re-check and refuse anything else - defense in depth, a tag is pasted
 * into a PowerShell single-quoted literal).
 * save   : Checkpoint-VM (VM may be running).
 * restore: Restore-VMSnapshot (requires the VM to be OFF - the ENGINE
 *          stops it first and restarts it after).
 * delete : Remove-VMSnapshot (VM may be running).
 * list   : one tag per line into out, returns count or -1. */
int nx_hv_snap_save(const char *vm_name, const char *tag);
int nx_hv_snap_restore(const char *vm_name, const char *tag);
int nx_hv_snap_delete(const char *vm_name, const char *tag);
int nx_hv_snap_list(const char *vm_name, char *out, int out_len);

/* Remove the VM (VM configuration; the VHDX is deleted by the engine as
 * part of the instance directory). force: also Stop/Turn-Off first. */
int nx_hv_vm_delete(const char *vm_name, bool force);

/* Snapshot info for one VM. max_age_ms: reuse the batch cache when
 * fresher than this (0 = always re-query). NX_HV_OK / NOTFOUND / errors. */
int nx_hv_vm_info(const char *vm_name, NxHvVmInfo *out, int max_age_ms);

/* Refresh the batch state cache (one powershell call listing every
 * NEXUS-* VM) and look the VM up in it. NX_HV_OK / NOTFOUND / errors. */
int nx_hv_vm_info_cached(const char *vm_name, NxHvVmInfo *out);

/* Resolve the Hyper-V worker process (vmwp.exe) pid for a RUNNING VM.
 * Returns NX_HV_OK with *pid_out set (0 when not resolvable), NOTFOUND
 * when the VM is gone. Used by the engine for crash supervision. */
int nx_hv_vmwp_pid(const char *vm_name, uint64_t *pid_out);

/* List every NEXUS-* VM currently registered on the host (fresh batch
 * query). Returns count filled into out[] or -1. */
int nx_hv_vm_list_all(NxHvVmInfo *out, int max);

/* ------------------------------------------------------------------ */
/* ADB endpoint discovery (Hyper-V only)                               */
/* ------------------------------------------------------------------ */

/* Resolve the guest IPv4 by the VM's static MAC (Get-NetNeighbor), with a
 * fallback /24 TCP-probe scan of the vEthernet subnet for an open ADB
 * port when the neighbor cache is empty. ip_out = "a.b.c.d".
 * NX_HV_OK / NOTFOUND / errors. */
int nx_hv_guest_ip(const char *mac, const char *veth_alias, int adb_port,
                   char *ip_out, int ip_len);

/* ------------------------------------------------------------------ */
/* Console                                                             */
/* ------------------------------------------------------------------ */

/* Open the Hyper-V VM Connect window for a VM (prefers "vmconnect -G
 * <guid>", falls back to "vmconnect localhost <name>"). Detached spawn.
 * NX_HV_OK / errors. */
int nx_hv_open_console(const char *vm_name, const char *guid);

#endif /* NEXUS_HYPERV_BACKEND_H */
