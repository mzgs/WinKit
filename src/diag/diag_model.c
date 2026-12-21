#include "diag_model.h"
#include "winkit_common.h"
#include <yyjson.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- Curated Windows BugCheck Catalog ---------------- */

static const diag_bugcheck_desc k_bugchecks[] = {
    {
        0x00000001u, "APC_INDEX_MISMATCH", "Kernel / Driver",
        "A kernel driver or filesystem filter exited with mismatched Asynchronous Procedure Call (APC) disable counts.",
        "Update storage, antivirus, or virtualization drivers; uninstall recently added kernel filter drivers."
    },
    {
        0x0000000Au, "IRQL_NOT_LESS_OR_EQUAL", "Driver / Memory",
        "A kernel-mode driver attempted to access pageable or invalid memory at an elevated interrupt request level (IRQL).",
        "Update network, GPU, audio, and chipset drivers; run Windows Memory Diagnostic if crashes occur across different drivers."
    },
    {
        0x00000012u, "TRAP_CAUSE_UNKNOWN", "Hardware / Kernel",
        "The processor raised an unexpected hardware trap that the kernel could not attribute to a specific fault.",
        "Check CPU/RAM stability, reset BIOS overclocks/XMP to stock, and update motherboard BIOS/UEFI firmware."
    },
    {
        0x00000018u, "REFERENCE_BY_POINTER", "Driver / Kernel",
        "A kernel object's reference count dropped below zero or was corrupted by a buggy driver.",
        "Update recently installed kernel drivers (antivirus, VPN, anti-cheat, or peripheral software) and check with Driver Verifier."
    },
    {
        0x00000019u, "BAD_POOL_HEADER", "Memory / Driver",
        "Kernel pool memory allocation metadata was overwritten or freed twice by a faulty driver.",
        "Update or remove recently added drivers and security suites; test RAM with MemTest86 / Windows Memory Diagnostic."
    },
    {
        0x0000001Au, "MEMORY_MANAGEMENT", "Memory / RAM",
        "A severe memory management error occurred in the Windows paging or physical memory subsystem.",
        "Run Windows Memory Diagnostic or MemTest86, reseat RAM sticks, disable unstable XMP/DOCP overclocks, and check SSD health."
    },
    {
        0x0000001Eu, "KMODE_EXCEPTION_NOT_HANDLED", "Kernel / Driver",
        "A kernel-mode program generated an unhandled exception (such as an access violation or divide-by-zero).",
        "Identify the faulting .sys driver, update BIOS and chipset/GPU drivers, and run SFC /scannow to verify system files."
    },
    {
        0x00000022u, "FILE_SYSTEM", "Storage / Filesystem",
        "A fatal error occurred in a Windows file system driver.",
        "Run chkdsk /f on system and data volumes, verify SMART drive health, and update storage controller drivers."
    },
    {
        0x00000023u, "FAT_FILE_SYSTEM", "Storage / Filesystem",
        "A problem occurred in fastfat.sys while reading or writing a FAT/FAT32 volume.",
        "Disconnect faulty USB drives or SD cards and run chkdsk /f on affected removable or EFI volumes."
    },
    {
        0x00000024u, "NTFS_FILE_SYSTEM", "Storage / Filesystem",
        "A critical error occurred inside ntfs.sys while accessing an NTFS disk volume.",
        "Run chkdsk C: /f /r, check SSD/HDD SMART health and SATA/NVMe cables, and update storage controller drivers."
    },
    {
        0x00000027u, "RDR_FILE_SYSTEM", "Network / Filesystem",
        "A fault occurred in the SMB/network redirector file system driver.",
        "Update network adapter drivers and VPN/security filter drivers that inspect SMB shares."
    },
    {
        0x0000002Eu, "DATA_BUS_ERROR", "Hardware / RAM",
        "A parity or data bus error was detected in system memory or PCIe/motherboard interconnect.",
        "Test RAM modules individually, check motherboard slots and PSU voltages, and update BIOS firmware."
    },
    {
        0x0000003Bu, "SYSTEM_SERVICE_EXCEPTION", "Driver / Kernel",
        "An unhandled exception occurred while transitioning from user-mode code into a privileged kernel routine.",
        "Update GPU drivers (often dxgkrnl/win32k), update Windows, and run SFC /scannow + DISM /RestoreHealth."
    },
    {
        0x0000003Fu, "NO_MORE_SYSTEM_PTES", "Memory / Driver",
        "The kernel ran out of System Page Table Entries due to a driver leaking I/O mappings.",
        "Update GPU, capture card, or storage drivers and check for memory-leaking background kernel drivers."
    },
    {
        0x00000044u, "MULTIPLE_IRP_COMPLETE_REQUESTS", "Driver / I/O",
        "A driver attempted to complete an I/O Request Packet (IRP) that had already been completed.",
        "Update USB, network, antivirus, and storage filter drivers; check for conflicting virtual drive tools."
    },
    {
        0x0000004Eu, "PFN_LIST_CORRUPT", "Memory / RAM",
        "The Page Frame Number (PFN) database tracking physical RAM pages was corrupted.",
        "Test RAM thoroughly (XMP instability or bad DIMM is common), update storage/NVMe firmware, and check drivers."
    },
    {
        0x00000050u, "PAGE_FAULT_IN_NONPAGED_AREA", "Memory / Driver",
        "Invalid system memory was referenced in a non-paged kernel region.",
        "Check RAM stability, update the implicated driver or antivirus software, and run chkdsk + SFC /scannow."
    },
    {
        0x00000051u, "REGISTRY_ERROR", "OS / Storage",
        "A critical I/O error or corruption occurred while reading a Windows Registry hive.",
        "Check system drive SMART health, run chkdsk /f, and restore from a System Restore Point or DISM repair."
    },
    {
        0x0000006Bu, "PROCESS1_INITIALIZATION_FAILED", "Boot / OS",
        "Initialization of the core Windows Session Manager (smss.exe) failed during boot.",
        "Run Startup Repair, check disk integrity with chkdsk, and verify BootCat.cache and system files with SFC."
    },
    {
        0x00000073u, "CONFIG_LIST_FAILED", "Boot / Registry",
        "One of the core system Registry hives (SYSTEM, SOFTWARE, SAM, SECURITY) could not be loaded.",
        "Verify disk health, run chkdsk /f, and recover system files or boot from Windows Recovery Environment."
    },
    {
        0x00000074u, "BAD_SYSTEM_CONFIG_INFO", "Boot / Registry",
        "The SYSTEM registry hive or BCD boot configuration contains invalid entries.",
        "Review recent BCD/msconfig changes (maxmem/numproc), restore a System Restore Point, or run Startup Repair."
    },
    {
        0x00000077u, "KERNEL_STACK_INPAGE_ERROR", "Storage / RAM",
        "A requested page of kernel stack data could not be read back from the paging file.",
        "Check NVMe/SATA drive SMART status, reseat storage cables, test RAM, and verify pagefile disk health."
    },
    {
        0x0000007Au, "KERNEL_DATA_INPAGE_ERROR", "Storage / RAM",
        "Kernel data could not be paged in from the pagefile due to a disk I/O error or bad sectors.",
        "Inspect drive health immediately (SMART / CrystalDiskInfo), reseat NVMe/SATA cables, and run chkdsk /r."
    },
    {
        0x0000007Bu, "INACCESSIBLE_BOOT_DEVICE", "Boot / Storage",
        "Windows lost access to the system boot partition during startup.",
        "Verify BIOS SATA/NVMe mode (AHCI vs RAID/VMD/IRST), check boot drive connection, and rebuild BCD if needed."
    },
    {
        0x0000007Eu, "SYSTEM_THREAD_EXCEPTION_NOT_HANDLED", "Kernel / Driver",
        "A system worker thread generated an exception that the error handler did not catch.",
        "Update GPU, audio, and chipset drivers, check BIOS updates, and verify disk free space on C:."
    },
    {
        0x0000007Fu, "UNEXPECTED_KERNEL_MODE_TRAP", "Hardware / Kernel",
        "The CPU generated an unexpected trap (double fault, stack overflow, or invalid opcode) in kernel mode.",
        "Remove CPU/RAM overclocks, test RAM stability, check CPU temperatures, and update offending kernel drivers."
    },
    {
        0x00000080u, "NMI_HARDWARE_FAILURE", "Hardware",
        "The motherboard asserted a Non-Maskable Interrupt (NMI) signaling a severe hardware fault.",
        "Inspect motherboard, RAM, PSU, and PCIe cards; check BIOS hardware logs and update UEFI firmware."
    },
    {
        0x0000008Eu, "KERNEL_MODE_EXCEPTION_NOT_HANDLED", "Kernel / Driver",
        "A kernel-mode application or driver threw an unhandled exception.",
        "Update graphics and chipset drivers, test system RAM, and check for incompatible security or anti-cheat drivers."
    },
    {
        0x0000009Cu, "MACHINE_CHECK_EXCEPTION", "Hardware / CPU",
        "A fatal uncorrectable hardware error was reported directly by the CPU's Machine Check Architecture.",
        "Reset CPU voltage/overclocking to defaults, check CPU cooler/temperatures, inspect PSU rails, and update BIOS."
    },
    {
        0x0000009Fu, "DRIVER_POWER_STATE_FAILURE", "Power / Driver",
        "A device driver failed to complete a sleep, hibernate, or power transition within the allowed timeout.",
        "Update chipset, USB, GPU, and Wi-Fi/Bluetooth drivers; try disabling Fast Startup in Windows power settings."
    },
    {
        0x000000A5u, "ACPI_BIOS_ERROR", "Firmware / BIOS",
        "The system BIOS/UEFI is not fully compliant with the Windows ACPI specification.",
        "Update motherboard BIOS/UEFI firmware to the latest release and reset BIOS settings to optimized defaults."
    },
    {
        0x000000BEu, "ATTEMPTED_WRITE_TO_READONLY_MEMORY", "Driver / Memory",
        "A kernel driver tried to modify a read-only memory page.",
        "Update or roll back the faulting .sys driver (commonly GPU, network, or antivirus/anti-cheat drivers)."
    },
    {
        0x000000C1u, "SPECIAL_POOL_DETECTED_MEMORY_CORRUPTION", "Driver / Memory",
        "Driver Verifier Special Pool caught a driver writing outside its allocated buffer.",
        "Check the faulting module in the dump and update or uninstall that driver; disable Driver Verifier once resolved."
    },
    {
        0x000000C2u, "BAD_POOL_CALLER", "Driver / Memory",
        "A kernel thread made an invalid pool request (double-free, wrong pool tag, or freeing unallocated memory).",
        "Update network, USB, audio, or security software drivers; uninstall recently added kernel utilities."
    },
    {
        0x000000C4u, "DRIVER_VERIFIER_DETECTED_VIOLATION", "Driver / Verifier",
        "Windows Driver Verifier caught a driver violating kernel API rules.",
        "Inspect the offending driver name and update or uninstall it; run 'verifier /reset' if stuck in a boot loop."
    },
    {
        0x000000C5u, "DRIVER_CORRUPTED_EXPOOL", "Driver / Memory",
        "A driver corrupted the kernel executive memory pool at an invalid IRQL.",
        "Update all third-party kernel drivers and security software; check RAM stability if multiple drivers fault."
    },
    {
        0x000000C9u, "DRIVER_VERIFIER_IOMANAGER_VIOLATION", "Driver / I/O",
        "Driver Verifier detected an illegal I/O Manager call by a device driver.",
        "Update or remove the flagged device driver and reset Driver Verifier once troubleshooting completes."
    },
    {
        0x000000CAu, "PNP_DETECTED_FATAL_ERROR", "Hardware / PnP",
        "The Plug and Play Manager encountered a fatal device driver or hardware enumeration violation.",
        "Unplug recently connected USB/PCIe peripherals and update motherboard chipset and USB controller drivers."
    },
    {
        0x000000CEu, "DRIVER_UNLOADED_WITHOUT_CANCELLING_PENDING_OPERATIONS", "Driver",
        "A driver unloaded while leaving active timers, DPCs, or callbacks still pointing to its freed code.",
        "Update or uninstall the named .sys driver (often older VPN, RGB lighting, monitoring, or anti-cheat drivers)."
    },
    {
        0x000000D1u, "DRIVER_IRQL_NOT_LESS_OR_EQUAL", "Driver / Memory",
        "A kernel driver accessed pageable memory while executing at too high an interrupt level (IRQL).",
        "Update the specific driver shown in the dump (frequently network/Wi-Fi, storage, USB, or GPU drivers)."
    },
    {
        0x000000D8u, "DRIVER_USED_EXCESSIVE_PTES", "Driver / Memory",
        "A faulty driver consumed an excessive number of System Page Table Entries.",
        "Update graphics, capture, or storage drivers that map large I/O buffers."
    },
    {
        0x000000E2u, "MANUALLY_INITIATED_CRASH", "Manual / Debug",
        "A crash dump was intentionally triggered by a user or debugger via keyboard shortcut or NMI.",
        "No hardware fault indicated; this Stop code occurs when Ctrl+ScrollLock crash-on-demand is invoked."
    },
    {
        0x000000E3u, "RESOURCE_NOT_OWNED", "Driver / Sync",
        "A thread tried to release a kernel synchronization lock it did not own.",
        "Update storage, filesystem filter, or antivirus drivers."
    },
    {
        0x000000EAu, "THREAD_STUCK_IN_DEVICE_DRIVER", "GPU / Driver",
        "A thread in a device driver (most commonly display/GPU) spun in an infinite loop waiting on hardware.",
        "Clean-reinstall GPU drivers (DDU), check GPU temperatures/power connectors, and remove GPU overclocks."
    },
    {
        0x000000EDu, "UNMOUNTABLE_BOOT_VOLUME", "Boot / Storage",
        "Windows was unable to mount the primary boot filesystem volume.",
        "Boot Windows Recovery, run chkdsk C: /r and bootrec /fixboot, and inspect drive SMART health."
    },
    {
        0x000000EFu, "CRITICAL_PROCESS_DIED", "OS / Storage",
        "A critical Windows process (such as csrss.exe, lsass.exe, wininit.exe, or services.exe) terminated unexpectedly.",
        "Run SFC /scannow and DISM /RestoreHealth, check SSD/NVMe health (disconnecting NVMe often causes this), and scan for malware."
    },
    {
        0x000000F2u, "HARDWARE_INTERRUPT_STORM", "Hardware / Driver",
        "The kernel detected an unhandled flood of level-triggered hardware interrupts.",
        "Update motherboard BIOS/chipset drivers, reseat PCIe devices, and update network/audio/USB drivers."
    },
    {
        0x000000F4u, "CRITICAL_OBJECT_TERMINATION", "OS / Storage",
        "A process or thread crucial to Windows operation exited or was forcibly terminated.",
        "Check system drive connection and SSD firmware, run SFC /scannow, and test RAM stability."
    },
    {
        0x000000F7u, "DRIVER_OVERRAN_STACK_BUFFER", "Driver / Security",
        "A driver corrupted a stack security cookie by writing past the end of a local stack buffer.",
        "Update the implicated driver immediately and check for corrupted system files or RAM instability."
    },
    {
        0x000000FEu, "BUGCODE_USB_DRIVER", "USB / Driver",
        "An unrecoverable error occurred inside the Windows USB controller driver stack.",
        "Disconnect faulty USB hubs/peripherals, update motherboard chipset/USB drivers, and disable USB selective suspend."
    },
    {
        0x00000101u, "CLOCK_WATCHDOG_TIMEOUT", "Hardware / CPU",
        "A secondary processor core failed to respond to an expected clock interrupt within the timeout window.",
        "Reset CPU overclocks/undervolts (PBO/Curve Optimizer/Vcore), update BIOS/UEFI microcode, and check CPU thermals."
    },
    {
        0x00000109u, "CRITICAL_STRUCTURE_CORRUPTION", "Kernel / Memory",
        "Kernel Patch Protection (PatchGuard) detected unauthorized modification or memory corruption of critical kernel code/data.",
        "Test RAM for bit flips, update antivirus/anti-cheat drivers, and scan for rootkits or outdated kernel tools."
    },
    {
        0x0000010Du, "WDF_VIOLATION", "Driver / WDF",
        "The Windows Driver Framework (KMDF/UMDF) detected an illegal operation in a device driver.",
        "Update USB, Bluetooth, Thunderbolt, docking station, or peripheral drivers."
    },
    {
        0x0000010Eu, "VIDEO_MEMORY_MANAGEMENT_INTERNAL", "GPU / Display",
        "The Windows video memory manager encountered an unrecoverable GPU memory fault.",
        "Clean-reinstall NVIDIA/AMD/Intel GPU drivers, test VRAM stability, and reduce GPU/memory overclocks."
    },
    {
        0x00000113u, "VIDEO_DXGKRNL_FATAL_ERROR", "GPU / Display",
        "The DirectX Graphics Kernel (dxgkrnl.sys) detected a fatal violation in the display driver or GPU.",
        "Clean-reinstall GPU and integrated graphics drivers, update chipset/BIOS, and disable unstable MUX/hybrid GPU settings."
    },
    {
        0x00000116u, "VIDEO_TDR_FAILURE", "GPU / Display",
        "The display driver stopped responding and Windows failed to reset the graphics hardware (TDR).",
        "Perform a clean GPU driver install (DDU), check GPU temps & PCIe power cables, remove GPU overclocks, and test PSU stability."
    },
    {
        0x00000117u, "VIDEO_TDR_TIMEOUT_DETECTED", "GPU / Display",
        "The display driver failed to respond in time during a graphics command.",
        "Update GPU drivers, verify GPU cooling and power delivery, and check for failing VRAM or unstable clocks."
    },
    {
        0x00000119u, "VIDEO_SCHEDULER_INTERNAL_ERROR", "GPU / Display",
        "The Windows DirectX video scheduler detected a fatal synchronization or command-queue error.",
        "Clean-reinstall GPU drivers, toggle Hardware-Accelerated GPU Scheduling, and update Windows + DirectX."
    },
    {
        0x0000011Eu, "VIDEO_TDR_ERROR", "GPU / Display",
        "A general graphics Timeout Detection and Recovery error occurred.",
        "Update GPU drivers, verify PCIe seating and power cables, and check GPU temperatures."
    },
    {
        0x00000124u, "WHEA_UNCORRECTABLE_ERROR", "Hardware / CPU",
        "Windows Hardware Error Architecture (WHEA) recorded a fatal CPU, cache, RAM, PCIe, or NVMe hardware error.",
        "Reset all CPU/RAM overclocks & undervolts, inspect Event Log WHEA-Logger events, check CPU temps, update BIOS, and test NVMe/GPU seating."
    },
    {
        0x0000012Bu, "FAULTY_HARDWARE_CORRUPTED_PAGE", "Memory / RAM",
        "Windows detected a single-bit or multi-bit memory corruption error in a compressed memory store page.",
        "Almost always defective or unstable RAM: run MemTest86/Windows Memory Diagnostic and disable aggressive XMP/EXPO timings."
    },
    {
        0x00000133u, "DPC_WATCHDOG_VIOLATION", "Driver / Latency",
        "A Deferred Procedure Call (DPC) ran for too long at DISPATCH_LEVEL, hanging the CPU core.",
        "Update SSD/NVMe firmware & controller drivers (stornvme/iaStor), GPU drivers, and Wi-Fi/Ethernet drivers."
    },
    {
        0x00000135u, "REGISTRY_FILTER_DRIVER_EXCEPTION", "Driver / Registry",
        "A kernel registry filter driver (typically security/antivirus) raised an unhandled exception.",
        "Update or temporarily uninstall third-party antivirus, EDR, or system monitoring tools."
    },
    {
        0x00000139u, "KERNEL_SECURITY_CHECK_FAILURE", "Kernel / Security",
        "The kernel detected corruption of a critical security data structure (such as a linked list or stack guard).",
        "Update kernel drivers (anti-cheat, VPN, GPU, audio), run SFC /scannow, and test RAM for memory errors."
    },
    {
        0x0000013Au, "KERNEL_MODE_HEAP_CORRUPTION", "Memory / Driver",
        "The kernel heap manager detected buffer overrun or use-after-free heap corruption.",
        "Update recently added drivers and security suites; test RAM stability if crashes occur randomly."
    },
    {
        0x00000141u, "VIDEO_ENGINE_TIMEOUT_DETECTED", "GPU / Display",
        "One of the GPU's display or compute engines failed to respond in time (often logged as a live dump).",
        "Update GPU drivers, monitor GPU temperatures, and test without GPU overclocks or undervolts."
    },
    {
        0x00000144u, "BUGCODE_USB3_DRIVER", "USB / Driver",
        "A fatal error occurred in the USB 3.x xHCI controller driver stack (USBXHCI.SYS).",
        "Update motherboard chipset & USB 3.x drivers, update BIOS, and disconnect suspect USB-C hubs or docks."
    },
    {
        0x0000014Fu, "PDC_WATCHDOG_TIMEOUT", "Power / Firmware",
        "A system component failed to respond to the Power Dependency Coordinator during a Modern Standby transition.",
        "Update BIOS/UEFI, chipset, Wi-Fi, and SSD drivers; check Modern Standby (S0ix) wake devices."
    },
    {
        0x00000154u, "UNEXPECTED_STORE_EXCEPTION", "Storage / RAM",
        "The Windows kernel memory compression store caught an unexpected I/O or page error.",
        "Check NVMe/SSD health and firmware, run chkdsk /f and SFC /scannow, and test RAM stability."
    },
    {
        0x00000192u, "KERNEL_AUTO_BOOST_LOCK_ACQUISITION_WITH_RAISED_IRQL", "Driver / Sync",
        "A driver acquired a priority-boosted kernel lock at an illegal elevated IRQL.",
        "Update storage, network, antivirus, or anti-cheat kernel drivers."
    },
    {
        0x000001D3u, "WIN32K_POWER_WATCHDOG_TIMEOUT", "GPU / Power",
        "The Win32k graphics/input subsystem hung during a power or monitor wake transition.",
        "Update GPU drivers, monitor docking station firmware, and update Windows."
    },
    {
        0x00020001u, "HYPERVISOR_ERROR", "Hypervisor / CPU",
        "The Windows Hyper-V / Virtualization-Based Security (VBS) hypervisor encountered a fatal error.",
        "Update motherboard BIOS/UEFI microcode, disable unstable CPU undervolts, and update Windows and VM/emulator software."
    },
    {
        0xC000021Au, "WINLOGON_FATAL_ERROR", "OS / Boot",
        "The Winlogon or CSRSS user-mode subsystem terminated unexpectedly, forcing Windows to halt.",
        "Boot Recovery, run SFC /scannow and DISM /RestoreHealth, uninstall recent broken updates, or use System Restore."
    },
};

static const diag_bugcheck_desc k_usermode_exceptions[] = {
    {
        0xC0000005u, "ACCESS_VIOLATION", "Application / Memory",
        "The application attempted to read or write an invalid or protected memory address.",
        "Update the crashing app, verify game/app files, check plugins/overlays, and test RAM if multiple apps crash."
    },
    {
        0xC0000006u, "IN_PAGE_ERROR", "Application / Storage",
        "The application could not load a code or data page from disk or a network share.",
        "Check disk SMART health, run chkdsk, and verify network connectivity if running from a share."
    },
    {
        0xC000001Du, "ILLEGAL_INSTRUCTION", "Application / CPU",
        "The application executed an unsupported or corrupted CPU instruction (e.g. missing AVX2 or corrupted binary).",
        "Reinstall or repair the application and verify CPU instruction set requirements."
    },
    {
        0xC0000094u, "INTEGER_DIVIDE_BY_ZERO", "Application / Logic",
        "The application attempted an integer division by zero.",
        "Update the application to the latest patch or report the crash dump to the vendor."
    },
    {
        0xC00000FDu, "STACK_OVERFLOW", "Application / Stack",
        "A thread in the application exhausted its call stack (typically runaway recursion).",
        "Update the application or disable problematic third-party plugins/extensions."
    },
    {
        0xC0000374u, "HEAP_CORRUPTION", "Application / Memory",
        "Windows detected heap metadata corruption inside the application process.",
        "Update the app, disable injecting overlays/hooks (RTSS, Discord, etc.), and repair Visual C++ runtimes."
    },
    {
        0xC0000409u, "STACK_BUFFER_OVERRUN", "Application / Security",
        "The application failed a security fast-fail check (stack buffer overrun or fail-fast assertion).",
        "Update the application and its VC++/.NET runtimes; check for corrupted settings or conflicting overlays."
    },
    {
        0x80000003u, "STATUS_BREAKPOINT", "Application / Debug",
        "The application hit an intentional debug breakpoint or assertion failure.",
        "Update the application or check its logs for the failing assertion."
    },
    {
        0xE06D7363u, "MSVC_CPP_EXCEPTION", "Application / C++",
        "An unhandled C++ exception escaped the application's main loop.",
        "Repair or update the application and install the latest Microsoft Visual C++ Redistributable."
    },
};

const diag_bugcheck_desc *diag_bugcheck_info(uint32_t code) {
    for (size_t i = 0; i < sizeof k_bugchecks / sizeof k_bugchecks[0]; ++i) {
        if (k_bugchecks[i].code == code) return &k_bugchecks[i];
    }
    return NULL;
}

size_t diag_bugcheck_catalog_count(void) {
    return sizeof k_bugchecks / sizeof k_bugchecks[0];
}

const diag_bugcheck_desc *diag_bugcheck_catalog_at(size_t index) {
    if (index >= sizeof k_bugchecks / sizeof k_bugchecks[0]) return NULL;
    return &k_bugchecks[index];
}

const diag_bugcheck_desc *diag_usermode_exception_info(uint32_t code) {
    for (size_t i = 0; i < sizeof k_usermode_exceptions / sizeof k_usermode_exceptions[0]; ++i) {
        if (k_usermode_exceptions[i].code == code) return &k_usermode_exceptions[i];
    }
    return NULL;
}

/* ---------------- Dynamic List Helpers ---------------- */

void diag_crash_list_init(diag_crash_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void diag_crash_list_clear(diag_crash_list *list) {
    if (!list) return;
    list->count = 0;
}

void diag_crash_list_free(diag_crash_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool diag_crash_list_push(diag_crash_list *list, const diag_crash_item *item) {
    if (!list || !item) return false;
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 16;
        diag_crash_item *p = realloc(list->items, next * sizeof *p);
        if (!p) return false;
        list->items = p;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool diag_crash_list_copy(diag_crash_list *dst, const diag_crash_list *src) {
    if (!dst || !src) return false;
    dst->count = 0;
    if (src->count == 0) return true;
    if (dst->cap < src->count) {
        diag_crash_item *p = realloc(dst->items, src->count * sizeof *p);
        if (!p) return false;
        dst->items = p;
        dst->cap = src->count;
    }
    memcpy(dst->items, src->items, src->count * sizeof *dst->items);
    dst->count = src->count;
    return true;
}

void diag_event_list_init(diag_event_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void diag_event_list_clear(diag_event_list *list) {
    if (!list) return;
    list->count = 0;
}

void diag_event_list_free(diag_event_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool diag_event_list_push(diag_event_list *list, const diag_event_item *item) {
    if (!list || !item) return false;
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 64;
        diag_event_item *p = realloc(list->items, next * sizeof *p);
        if (!p) return false;
        list->items = p;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool diag_event_list_copy(diag_event_list *dst, const diag_event_list *src) {
    if (!dst || !src) return false;
    dst->count = 0;
    if (src->count == 0) return true;
    if (dst->cap < src->count) {
        diag_event_item *p = realloc(dst->items, src->count * sizeof *p);
        if (!p) return false;
        dst->items = p;
        dst->cap = src->count;
    }
    memcpy(dst->items, src->items, src->count * sizeof *dst->items);
    dst->count = src->count;
    return true;
}

/* ---------------- Labels ---------------- */

const char *diag_crash_source_label(diag_crash_source source) {
    switch (source) {
    case DIAG_CRASH_MINIDUMP:          return "Minidump";
    case DIAG_CRASH_MEMORY_DMP:        return "MEMORY.DMP";
    case DIAG_CRASH_EVENTLOG_BUGCHECK: return "Event 1001";
    default:                           return "Unknown";
    }
}

const char *diag_dump_format_label(diag_dump_format fmt) {
    switch (fmt) {
    case DIAG_DUMP_PAGEDU64: return "Kernel Dump (64-bit)";
    case DIAG_DUMP_PAGEDUMP: return "Kernel Dump (32-bit)";
    case DIAG_DUMP_MDMP:     return "User-Mode Minidump (MDMP)";
    default:                 return "Event Log Record";
    }
}

const char *diag_event_level_label(diag_event_level level) {
    switch (level) {
    case DIAG_LEVEL_CRITICAL: return "Critical";
    case DIAG_LEVEL_ERROR:    return "Error";
    case DIAG_LEVEL_WARNING:  return "Warning";
    case DIAG_LEVEL_INFO:     return "Information";
    default:                  return "All";
    }
}

const char *diag_event_category_label(diag_event_category cat) {
    switch (cat) {
    case DIAG_CAT_ALL:                 return "All Errors & Critical";
    case DIAG_CAT_UNEXPECTED_SHUTDOWN: return "Unexpected Shutdowns (KP-41)";
    case DIAG_CAT_APP_CRASH:           return "App Crashes (1000 / 1002)";
    case DIAG_CAT_DISK_NTFS:           return "Disk & NTFS Errors";
    case DIAG_CAT_HARDWARE_WHEA:       return "Hardware / WHEA";
    case DIAG_CAT_DRIVER_SERVICE:      return "Driver & Service Failures";
    default:                           return "Other";
    }
}

const char *diag_event_category_short_label(diag_event_category cat) {
    switch (cat) {
    case DIAG_CAT_UNEXPECTED_SHUTDOWN: return "Shutdown / BSOD";
    case DIAG_CAT_APP_CRASH:           return "App Crash";
    case DIAG_CAT_DISK_NTFS:           return "Disk / NTFS";
    case DIAG_CAT_HARDWARE_WHEA:       return "Hardware / WHEA";
    case DIAG_CAT_DRIVER_SERVICE:      return "Driver / Service";
    default:                           return "System / App";
    }
}

/* ---------------- Pure Timestamp Conversion (Civil Date Algorithm) ---------------- */

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2) ? 1 : 0;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *y_out, unsigned *m_out, unsigned *d_out) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned m = mp + (mp < 10u ? 3u : (unsigned)-9);
    y += (m <= 2u) ? 1 : 0;
    *y_out = y;
    *m_out = m;
    *d_out = d;
}

int64_t diag_filetime_to_unix(uint64_t filetime) {
    static const uint64_t k_epoch_diff = 116444736000000000ULL;
    if (filetime < k_epoch_diff) return 0;
    return (int64_t)((filetime - k_epoch_diff) / 10000000ULL);
}

void diag_format_timestamp_utc(int64_t unix_sec, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (unix_sec <= 0) {
        out[0] = '\0';
        return;
    }
    int64_t days = unix_sec / 86400;
    int64_t rem = unix_sec % 86400;
    if (rem < 0) {
        rem += 86400;
        days -= 1;
    }
    int year = 1970;
    unsigned month = 1, day = 1;
    civil_from_days(days, &year, &month, &day);
    unsigned hour = (unsigned)(rem / 3600);
    unsigned min = (unsigned)((rem % 3600) / 60);
    unsigned sec = (unsigned)(rem % 60);
    snprintf(out, cap, "%04d-%02u-%02u %02u:%02u:%02u", year, month, day, hour, min, sec);
}

void diag_format_timestamp_local(int64_t unix_sec, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (unix_sec <= 0) {
        out[0] = '\0';
        return;
    }
    time_t t = (time_t)unix_sec;
    struct tm tm_buf;
    if (localtime_s(&tm_buf, &t) == 0) {
        if (strftime(out, cap, "%Y-%m-%d %H:%M:%S", &tm_buf) > 0) {
            return;
        }
    }
    diag_format_timestamp_utc(unix_sec, out, cap);
}

static bool parse_fixed_digits(const char *s, size_t n, int *out) {
    int v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

bool diag_parse_iso8601_utc(const char *iso, int64_t *unix_out, char *display_out, size_t display_cap) {
    if (unix_out) *unix_out = 0;
    if (display_out && display_cap > 0) display_out[0] = '\0';
    if (!iso || strlen(iso) < 19) return false;

    int year = 0, month = 0, day = 0, hour = 0, min = 0, sec = 0;
    if (!parse_fixed_digits(iso + 0, 4, &year) || iso[4] != '-' ||
        !parse_fixed_digits(iso + 5, 2, &month) || iso[7] != '-' ||
        !parse_fixed_digits(iso + 8, 2, &day) || (iso[10] != 'T' && iso[10] != ' ') ||
        !parse_fixed_digits(iso + 11, 2, &hour) || iso[13] != ':' ||
        !parse_fixed_digits(iso + 14, 2, &min) || iso[16] != ':' ||
        !parse_fixed_digits(iso + 17, 2, &sec)) {
        return false;
    }
    if (year < 1970 || year > 9999 || month < 1 || month > 12 ||
        day < 1 || day > 31 || hour < 0 || hour > 23 ||
        min < 0 || min > 59 || sec < 0 || sec > 60) {
        return false;
    }
    if (sec == 60) sec = 59;

    int64_t days = days_from_civil(year, (unsigned)month, (unsigned)day);
    int64_t epoch = days * 86400 + (int64_t)hour * 3600 + (int64_t)min * 60 + (int64_t)sec;

    /* Optional timezone offset (+HH:MM or -HH:MM) after fractional seconds */
    const char *p = iso + 19;
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') ++p;
    }
    if (*p == '+' || *p == '-') {
        int sign = (*p == '+') ? 1 : -1;
        int oh = 0, om = 0;
        if (strlen(p + 1) >= 5 && parse_fixed_digits(p + 1, 2, &oh) &&
            p[3] == ':' && parse_fixed_digits(p + 4, 2, &om)) {
            epoch -= (int64_t)sign * ((int64_t)oh * 3600 + (int64_t)om * 60);
        }
    }

    if (unix_out) *unix_out = epoch;
    if (display_out && display_cap > 0) {
        diag_format_timestamp_utc(epoch, display_out, display_cap);
    }
    return true;
}

/* ---------------- Binary Dump Parser (PAGEDU64 / PAGEDUMP / MDMP) ---------------- */

static bool span_ok(size_t total_len, size_t offset, size_t need) {
    return offset <= total_len && need <= (total_len - offset);
}

static uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static const char *machine_type_to_arch(uint32_t machine) {
    switch (machine) {
    case 0x8664u: return "x64";
    case 0x014Cu: return "x86";
    case 0xAA64u: return "ARM64";
    case 0x01C4u: return "ARM";
    default:      return "Unknown";
    }
}

static const char *mdmp_proc_arch(uint16_t arch) {
    switch (arch) {
    case 9u:  return "x64";
    case 0u:  return "x86";
    case 12u: return "ARM64";
    case 5u:  return "ARM";
    default:  return "Unknown";
    }
}

void diag_crash_populate_bugcheck_meta(diag_crash_item *item) {
    if (!item) return;
    snprintf(item->bugcheck_hex, sizeof item->bugcheck_hex, "0x%08X", item->bugcheck_code);

    const diag_bugcheck_desc *desc = item->is_usermode_dump
        ? diag_usermode_exception_info(item->bugcheck_code)
        : diag_bugcheck_info(item->bugcheck_code);
    if (!desc && item->is_usermode_dump) {
        desc = diag_bugcheck_info(item->bugcheck_code);
    }

    if (desc) {
        snprintf(item->bugcheck_name, sizeof item->bugcheck_name, "%s", desc->name);
        snprintf(item->bugcheck_category, sizeof item->bugcheck_category, "%s", desc->category);
        snprintf(item->bugcheck_summary, sizeof item->bugcheck_summary, "%s", desc->summary);
        snprintf(item->bugcheck_advice, sizeof item->bugcheck_advice, "%s", desc->advice);
    } else if (item->bugcheck_code == 0 && item->access_denied) {
        snprintf(item->bugcheck_name, sizeof item->bugcheck_name, "MINIDUMP (ELEVATION REQUIRED)");
        snprintf(item->bugcheck_category, sizeof item->bugcheck_category, "Access Restricted");
        snprintf(item->bugcheck_summary, sizeof item->bugcheck_summary,
                 "Dump file exists on disk, but reading its binary header requires Administrator privileges.");
        snprintf(item->bugcheck_advice, sizeof item->bugcheck_advice,
                 "Restart WinKit as Administrator to parse the Stop code, parameters, and probable driver.");
    } else if (item->is_usermode_dump) {
        snprintf(item->bugcheck_name, sizeof item->bugcheck_name, "USER_MODE_CRASH");
        snprintf(item->bugcheck_category, sizeof item->bugcheck_category, "Application");
        snprintf(item->bugcheck_summary, sizeof item->bugcheck_summary,
                 "User-mode minidump captured with exception code 0x%08X.", item->bugcheck_code);
        snprintf(item->bugcheck_advice, sizeof item->bugcheck_advice,
                 "Inspect the faulting module or open the minidump in WinDbg for a full stack trace.");
    } else {
        snprintf(item->bugcheck_name, sizeof item->bugcheck_name, "UNKNOWN_BUGCHECK");
        snprintf(item->bugcheck_category, sizeof item->bugcheck_category, "Kernel / Unknown");
        snprintf(item->bugcheck_summary, sizeof item->bugcheck_summary,
                 "Windows halted with Stop code 0x%08X.", item->bugcheck_code);
        snprintf(item->bugcheck_advice, sizeof item->bugcheck_advice,
                 "Check the probable driver and parameters below, update drivers/BIOS, or inspect this dump in WinDbg.");
    }
}

static bool is_mod_char(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.';
}

static bool is_core_windows_module(const char *name) {
    static const char *const k_core[] = {
        "ntoskrnl.exe", "ntkrnlmp.exe", "ntkrnlpa.exe", "ntkrpamp.exe",
        "hal.dll", "halmacpi.dll", "kdcom.dll", "kd.dll", "bootvid.dll",
        "ci.dll", "clfs.sys", "tm.sys", "pshed.dll", "mcupdate_genuineintel.dll",
        "mcupdate_authenticamd.dll", "winload.exe", "winload.efi",
        "kernel32.dll", "kernelbase.dll", "ntdll.dll", "user32.dll",
        "msvcrt.dll", "ucrtbase.dll", "combase.dll", "rpcrt4.dll",
        "sechost.dll", "advapi32.dll", "gdi32.dll", "shell32.dll",
        "win32u.dll", "wow64.dll", "wow64cpu.dll", "wow64win.dll",
        "werfault.exe", "crashdmp.sys", "dumpfve.sys", "dump_dumpfve.sys",
        "dump_diskdump.sys", "dump_stornvme.sys", "dump_storahci.sys",
    };
    for (size_t i = 0; i < sizeof k_core / sizeof k_core[0]; ++i) {
        if (winkit_str_eq_ci(name, k_core[i])) return true;
    }
    return false;
}

typedef struct {
    char names[DIAG_MAX_DUMP_MODULES][64];
    size_t count;
} mod_bag;

static void mod_bag_add(mod_bag *bag, const char *raw) {
    if (!bag || !raw || !raw[0] || bag->count >= DIAG_MAX_DUMP_MODULES) return;

    /* Extract basename after last '/' or '\\' */
    const char *base = raw;
    for (const char *p = raw; *p; ++p) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    size_t len = strlen(base);
    if (len < 5 || len >= 60) return;

    /* Must start with alphanumeric or underscore */
    if (!isalnum((unsigned char)base[0]) && base[0] != '_') return;

    /* Validate characters and require .sys / .dll / .exe suffix */
    if (!winkit_str_ends_with_ci(base, ".sys") &&
        !winkit_str_ends_with_ci(base, ".dll") &&
        !winkit_str_ends_with_ci(base, ".exe")) {
        return;
    }
    /* Reject names that have multiple dots immediately adjacent or only extension */
    if (len <= 4 || base[len - 5] == '.') return;
    for (size_t i = 0; i < len; ++i) {
        if (!is_mod_char((unsigned char)base[i])) return;
    }

    /* Deduplicate case-insensitively */
    for (size_t i = 0; i < bag->count; ++i) {
        if (winkit_str_eq_ci(bag->names[i], base)) return;
    }
    snprintf(bag->names[bag->count], sizeof bag->names[bag->count], "%s", base);
    bag->count++;
}

static void mod_bag_finalize(const mod_bag *bag,
                             char *probable_out, size_t probable_cap,
                             char *modules_out, size_t modules_cap) {
    if (probable_out && probable_cap > 0) probable_out[0] = '\0';
    if (modules_out && modules_cap > 0) modules_out[0] = '\0';
    if (!bag || bag->count == 0) return;

    /* Priority for probable culprit:
     * 1. Non-core .sys driver
     * 2. Any .sys driver
     * 3. Non-core .dll or .exe
     * 4. First detected module */
    const char *best = NULL;
    for (size_t i = 0; i < bag->count; ++i) {
        if (winkit_str_ends_with_ci(bag->names[i], ".sys") &&
            !is_core_windows_module(bag->names[i])) {
            best = bag->names[i];
            break;
        }
    }
    if (!best) {
        for (size_t i = 0; i < bag->count; ++i) {
            if (winkit_str_ends_with_ci(bag->names[i], ".sys")) {
                best = bag->names[i];
                break;
            }
        }
    }
    if (!best) {
        for (size_t i = 0; i < bag->count; ++i) {
            if (!is_core_windows_module(bag->names[i])) {
                best = bag->names[i];
                break;
            }
        }
    }
    if (!best) best = bag->names[0];

    if (probable_out && probable_cap > 0 && best) {
        snprintf(probable_out, probable_cap, "%s", best);
    }

    if (modules_out && modules_cap > 0) {
        size_t pos = 0;
        for (size_t i = 0; i < bag->count; ++i) {
            int n = snprintf(modules_out + pos, modules_cap - pos, "%s%s",
                             (i > 0) ? ", " : "", bag->names[i]);
            if (n < 0 || (size_t)n >= modules_cap - pos) break;
            pos += (size_t)n;
        }
    }
}

static bool match_ext_ascii(const uint8_t *p, size_t rem) {
    if (rem < 4 || p[0] != '.') return false;
    char a = (char)tolower(p[1]);
    char b = (char)tolower(p[2]);
    char c = (char)tolower(p[3]);
    return (a == 's' && b == 'y' && c == 's') ||
           (a == 'd' && b == 'l' && c == 'l') ||
           (a == 'e' && b == 'x' && c == 'e');
}

static bool match_ext_utf16le(const uint8_t *p, size_t rem) {
    if (rem < 8 || p[0] != '.' || p[1] != 0 || p[3] != 0 || p[5] != 0 || p[7] != 0) {
        return false;
    }
    char a = (char)tolower(p[2]);
    char b = (char)tolower(p[4]);
    char c = (char)tolower(p[6]);
    return (a == 's' && b == 'y' && c == 's') ||
           (a == 'd' && b == 'l' && c == 'l') ||
           (a == 'e' && b == 'x' && c == 'e');
}

size_t diag_extract_dump_modules(const uint8_t *buf, size_t len,
                                 char *probable_out, size_t probable_cap,
                                 char *modules_out, size_t modules_cap) {
    if (probable_out && probable_cap > 0) probable_out[0] = '\0';
    if (modules_out && modules_cap > 0) modules_out[0] = '\0';
    if (!buf || len < 5) return 0;

    mod_bag bag;
    memset(&bag, 0, sizeof bag);

    size_t scan_limit = len > DIAG_MAX_DUMP_SCAN_BYTES ? DIAG_MAX_DUMP_SCAN_BYTES : len;

    /* Pass 1: UTF-16LE module paths/names (standard Windows kernel dump format) */
    for (size_t i = 2; i + 8 <= scan_limit && bag.count < DIAG_MAX_DUMP_MODULES; i += 2) {
        if (buf[i] != '.' || buf[i + 1] != 0) continue;
        if (!match_ext_utf16le(buf + i, scan_limit - i)) continue;
        /* Next UTF-16 char must not be alphanumeric/underscore/dot */
        if (i + 10 <= scan_limit && buf[i + 9] == 0 && is_mod_char(buf[i + 8])) continue;

        /* Walk backward to start of filename */
        size_t start = i;
        while (start >= 2 && (i - start) < 110 && buf[start - 1] == 0 &&
               is_mod_char(buf[start - 2])) {
            start -= 2;
        }
        size_t chars = ((i + 8) - start) / 2;
        if (chars >= 5 && chars < 60) {
            char name[64];
            for (size_t k = 0; k < chars; ++k) {
                name[k] = (char)buf[start + k * 2];
            }
            name[chars] = '\0';
            mod_bag_add(&bag, name);
        }
    }

    /* Pass 2: ASCII module names (PDB/debug metadata or synthetic dumps) */
    for (size_t i = 1; i + 4 <= scan_limit && bag.count < DIAG_MAX_DUMP_MODULES; ++i) {
        if (buf[i] != '.') continue;
        if (!match_ext_ascii(buf + i, scan_limit - i)) continue;
        if (i + 4 < scan_limit && is_mod_char(buf[i + 4])) continue;

        size_t start = i;
        while (start > 0 && (i - start) < 55 && is_mod_char(buf[start - 1])) {
            start--;
        }
        size_t chars = (i + 4) - start;
        if (chars >= 5 && chars < 60) {
            char name[64];
            memcpy(name, buf + start, chars);
            name[chars] = '\0';
            mod_bag_add(&bag, name);
        }
    }

    mod_bag_finalize(&bag, probable_out, probable_cap, modules_out, modules_cap);
    return bag.count;
}

static bool parse_mdmp_buffer(const uint8_t *buf, size_t len, diag_crash_item *out) {
    if (!span_ok(len, 0, 32)) return false;

    out->dump_format = DIAG_DUMP_MDMP;
    out->is_usermode_dump = true;
    out->header_parsed = true;
    snprintf(out->arch, sizeof out->arch, "Unknown");

    uint32_t num_streams = read_u32_le(buf + 0x08);
    uint32_t dir_rva = read_u32_le(buf + 0x0C);
    uint32_t timestamp = read_u32_le(buf + 0x14);
    if (timestamp > 0) {
        out->timestamp = (int64_t)timestamp;
        diag_format_timestamp_utc(out->timestamp, out->time_display, sizeof out->time_display);
    }

    mod_bag bag;
    memset(&bag, 0, sizeof bag);

    uint32_t max_streams = num_streams > 64u ? 64u : num_streams;
    for (uint32_t i = 0; i < max_streams; ++i) {
        size_t entry_off = (size_t)dir_rva + (size_t)i * 12u;
        if (!span_ok(len, entry_off, 12u)) break;

        uint32_t stream_type = read_u32_le(buf + entry_off + 0);
        uint32_t data_size = read_u32_le(buf + entry_off + 4);
        uint32_t data_rva = read_u32_le(buf + entry_off + 8);
        if (!span_ok(len, data_rva, data_size)) continue;

        if (stream_type == 7u && data_size >= 20u) {
            /* SystemInfoStream */
            uint16_t arch = read_u16_le(buf + data_rva + 0);
            snprintf(out->arch, sizeof out->arch, "%s", mdmp_proc_arch(arch));
            out->num_processors = buf[data_rva + 6];
            out->os_major = read_u32_le(buf + data_rva + 8);
            out->os_minor = read_u32_le(buf + data_rva + 12);
            out->os_build = read_u32_le(buf + data_rva + 16);
        } else if (stream_type == 6u && data_size >= 40u) {
            /* ExceptionStream */
            out->bugcheck_code = read_u32_le(buf + data_rva + 8);
            out->param1 = read_u64_le(buf + data_rva + 24); /* ExceptionAddress */
            uint32_t nparams = read_u32_le(buf + data_rva + 32);
            if (nparams >= 1u && data_size >= 48u) out->param2 = read_u64_le(buf + data_rva + 40);
            if (nparams >= 2u && data_size >= 56u) out->param3 = read_u64_le(buf + data_rva + 48);
            if (nparams >= 3u && data_size >= 64u) out->param4 = read_u64_le(buf + data_rva + 56);
        } else if (stream_type == 4u && data_size >= 4u) {
            /* ModuleListStream */
            uint32_t num_mods = read_u32_le(buf + data_rva);
            if (num_mods > 128u) num_mods = 128u;
            for (uint32_t m = 0; m < num_mods && bag.count < DIAG_MAX_DUMP_MODULES; ++m) {
                size_t mod_off = (size_t)data_rva + 4u + (size_t)m * 108u;
                if (!span_ok(len, mod_off, 108u)) break;
                uint32_t name_rva = read_u32_le(buf + mod_off + 20u);
                if (!span_ok(len, name_rva, 4u)) continue;
                uint32_t str_bytes = read_u32_le(buf + name_rva);
                if (str_bytes > 1024u || !span_ok(len, (size_t)name_rva + 4u, str_bytes)) continue;

                char ascii[256];
                size_t pos = 0;
                for (uint32_t b = 0; b + 1 < str_bytes && pos + 1 < sizeof ascii; b += 2) {
                    uint16_t ch = read_u16_le(buf + name_rva + 4u + b);
                    if (ch == 0) break;
                    ascii[pos++] = (ch < 128u) ? (char)ch : '?';
                }
                ascii[pos] = '\0';
                mod_bag_add(&bag, ascii);
            }
        }
    }

    if (bag.count > 0) {
        mod_bag_finalize(&bag, out->probable_driver, sizeof out->probable_driver,
                         out->modules_list, sizeof out->modules_list);
    } else {
        diag_extract_dump_modules(buf, len, out->probable_driver, sizeof out->probable_driver,
                                  out->modules_list, sizeof out->modules_list);
    }

    diag_crash_populate_bugcheck_meta(out);
    return true;
}

bool diag_parse_dump_buffer(const uint8_t *buf, size_t len, diag_crash_item *out) {
    if (!buf || !out || len < 8) return false;

    /* Preserve caller-populated file path / metadata fields while clearing parsed fields */
    out->dump_format = DIAG_DUMP_NONE;
    out->is_usermode_dump = false;
    out->header_parsed = false;

    if (memcmp(buf, "PAGEDU64", 8) == 0) {
        if (!span_ok(len, 0, 0x60)) return false;

        out->dump_format = DIAG_DUMP_PAGEDU64;
        out->header_parsed = true;
        out->os_major = read_u32_le(buf + 0x008);
        out->os_minor = read_u32_le(buf + 0x00C);
        out->os_build = out->os_minor;

        uint32_t machine = read_u32_le(buf + 0x030);
        snprintf(out->arch, sizeof out->arch, "%s", machine_type_to_arch(machine));
        out->num_processors = read_u32_le(buf + 0x034);
        out->bugcheck_code = read_u32_le(buf + 0x038);
        out->param1 = read_u64_le(buf + 0x040);
        out->param2 = read_u64_le(buf + 0x048);
        out->param3 = read_u64_le(buf + 0x050);
        out->param4 = read_u64_le(buf + 0x058);

        if (span_ok(len, 0xFA8, 8)) {
            uint64_t ft = read_u64_le(buf + 0xFA8);
            int64_t ts = diag_filetime_to_unix(ft);
            if (ts > 0) {
                out->timestamp = ts;
                diag_format_timestamp_utc(ts, out->time_display, sizeof out->time_display);
            }
        }

        diag_extract_dump_modules(buf, len, out->probable_driver, sizeof out->probable_driver,
                                  out->modules_list, sizeof out->modules_list);
        diag_crash_populate_bugcheck_meta(out);
        return true;
    }

    if (memcmp(buf, "PAGEDUMP", 8) == 0) {
        if (!span_ok(len, 0, 0x3C)) return false;

        out->dump_format = DIAG_DUMP_PAGEDUMP;
        out->header_parsed = true;
        out->os_major = read_u32_le(buf + 0x008);
        out->os_minor = read_u32_le(buf + 0x00C);
        out->os_build = out->os_minor;

        uint32_t machine = read_u32_le(buf + 0x020);
        snprintf(out->arch, sizeof out->arch, "%s", machine_type_to_arch(machine));
        out->num_processors = read_u32_le(buf + 0x024);
        out->bugcheck_code = read_u32_le(buf + 0x028);
        out->param1 = (uint64_t)read_u32_le(buf + 0x02C);
        out->param2 = (uint64_t)read_u32_le(buf + 0x030);
        out->param3 = (uint64_t)read_u32_le(buf + 0x034);
        out->param4 = (uint64_t)read_u32_le(buf + 0x038);

        if (span_ok(len, 0xF98, 8)) {
            uint64_t ft = read_u64_le(buf + 0xF98);
            int64_t ts = diag_filetime_to_unix(ft);
            if (ts > 0) {
                out->timestamp = ts;
                diag_format_timestamp_utc(ts, out->time_display, sizeof out->time_display);
            }
        }

        diag_extract_dump_modules(buf, len, out->probable_driver, sizeof out->probable_driver,
                                  out->modules_list, sizeof out->modules_list);
        diag_crash_populate_bugcheck_meta(out);
        return true;
    }

    if (memcmp(buf, "MDMP", 4) == 0) {
        return parse_mdmp_buffer(buf, len, out);
    }

    return false;
}

/* ---------------- Event Classifier ---------------- */

diag_event_category diag_classify_event(const char *channel, const char *provider,
                                        uint32_t event_id) {
    const char *prov = provider ? provider : "";
    const char *chan = channel ? channel : "";

    /* Unexpected Shutdowns & BSODs */
    if ((winkit_str_eq_ci(prov, "Microsoft-Windows-Kernel-Power") && event_id == 41u) ||
        (winkit_str_eq_ci(prov, "EventLog") && event_id == 6008u) ||
        ((winkit_str_eq_ci(prov, "Microsoft-Windows-WER-SystemErrorReporting") ||
          winkit_str_eq_ci(prov, "BugCheck")) && event_id == 1001u)) {
        return DIAG_CAT_UNEXPECTED_SHUTDOWN;
    }

    /* App Crashes & Hangs */
    if ((winkit_str_eq_ci(prov, "Application Error") && event_id == 1000u) ||
        (winkit_str_eq_ci(prov, "Application Hang") && event_id == 1002u) ||
        (winkit_str_eq_ci(prov, ".NET Runtime") && event_id == 1026u) ||
        (winkit_str_eq_ci(prov, "Windows Error Reporting") &&
         winkit_str_eq_ci(chan, "Application") && event_id == 1001u)) {
        return DIAG_CAT_APP_CRASH;
    }

    /* Hardware / WHEA */
    if (winkit_str_contains_ci(prov, "WHEA-Logger") ||
        winkit_str_contains_ci(prov, "WHEA")) {
        return DIAG_CAT_HARDWARE_WHEA;
    }

    /* Disk & NTFS Errors */
    if (winkit_str_eq_ci(prov, "disk") ||
        winkit_str_eq_ci(prov, "Ntfs") ||
        winkit_str_eq_ci(prov, "Microsoft-Windows-Ntfs") ||
        winkit_str_eq_ci(prov, "storahci") ||
        winkit_str_eq_ci(prov, "stornvme") ||
        winkit_str_eq_ci(prov, "volmgr") ||
        winkit_str_eq_ci(prov, "volsnap") ||
        winkit_str_eq_ci(prov, "partmgr") ||
        winkit_str_eq_ci(prov, "atapi") ||
        winkit_str_starts_with_ci(prov, "iaStor") ||
        winkit_str_contains_ci(prov, "StorageSpaces") ||
        winkit_str_contains_ci(prov, "DiskDiagnostic")) {
        return DIAG_CAT_DISK_NTFS;
    }
    if (winkit_str_eq_ci(chan, "System") &&
        (event_id == 7u || event_id == 11u || event_id == 51u ||
         event_id == 55u || event_id == 98u || event_id == 129u ||
         event_id == 140u || event_id == 153u || event_id == 157u)) {
        if (winkit_str_contains_ci(prov, "disk") || winkit_str_contains_ci(prov, "ntfs") ||
            winkit_str_contains_ci(prov, "stor") || winkit_str_contains_ci(prov, "nvme") ||
            winkit_str_contains_ci(prov, "vol") || winkit_str_contains_ci(prov, "scsi") ||
            winkit_str_contains_ci(prov, "ahci")) {
            return DIAG_CAT_DISK_NTFS;
        }
    }

    /* Driver & Service Failures */
    if (winkit_str_eq_ci(prov, "Service Control Manager") ||
        winkit_str_eq_ci(prov, "Display") ||
        winkit_str_eq_ci(prov, "nvlddmkm") ||
        winkit_str_eq_ci(prov, "amdkmdag") ||
        winkit_str_eq_ci(prov, "amdwddmg") ||
        winkit_str_eq_ci(prov, "igfx") ||
        winkit_str_eq_ci(prov, "Microsoft-Windows-Kernel-PnP") ||
        winkit_str_contains_ci(prov, "DriverFrameworks")) {
        return DIAG_CAT_DRIVER_SERVICE;
    }

    return DIAG_CAT_OTHER;
}

/* ---------------- Pure XML Event Log Parser ---------------- */

static void xml_unescape_copy(const char *src, size_t src_len, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    size_t out = 0;
    size_t i = 0;
    while (i < src_len && out + 1 < dst_cap) {
        if (src[i] == '&') {
            if (i + 5 <= src_len && memcmp(src + i, "&amp;", 5) == 0) {
                dst[out++] = '&'; i += 5; continue;
            }
            if (i + 4 <= src_len && memcmp(src + i, "&lt;", 4) == 0) {
                dst[out++] = '<'; i += 4; continue;
            }
            if (i + 4 <= src_len && memcmp(src + i, "&gt;", 4) == 0) {
                dst[out++] = '>'; i += 4; continue;
            }
            if (i + 6 <= src_len && memcmp(src + i, "&quot;", 6) == 0) {
                dst[out++] = '"'; i += 6; continue;
            }
            if (i + 6 <= src_len && memcmp(src + i, "&apos;", 6) == 0) {
                dst[out++] = '\''; i += 6; continue;
            }
            if (i + 3 < src_len && src[i + 1] == '#') {
                const char *semi = memchr(src + i + 2, ';', src_len - (i + 2));
                if (semi && (size_t)(semi - (src + i)) <= 10) {
                    unsigned long code = 0;
                    if (src[i + 2] == 'x' || src[i + 2] == 'X') {
                        code = strtoul(src + i + 3, NULL, 16);
                    } else {
                        code = strtoul(src + i + 2, NULL, 10);
                    }
                    if (code >= 32 && code < 127) {
                        dst[out++] = (char)code;
                    } else if (code == '\n' || code == '\r' || code == '\t') {
                        dst[out++] = ' ';
                    }
                    i = (size_t)(semi - src) + 1;
                    continue;
                }
            }
        }
        char ch = src[i++];
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        dst[out++] = ch;
    }
    dst[out] = '\0';
    /* Trim trailing whitespace */
    while (out > 0 && dst[out - 1] == ' ') {
        dst[--out] = '\0';
    }
}

/* Find opening tag <tag_name ...> inside [start, end) */
static const char *xml_find_open_tag(const char *start, const char *end, const char *tag_name,
                                     const char **tag_end_out) {
    size_t tlen = strlen(tag_name);
    const char *p = start;
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) return NULL;
        if ((size_t)(end - lt) > tlen + 1 &&
            _strnicmp(lt + 1, tag_name, tlen) == 0) {
            char next = lt[1 + tlen];
            if (next == '>' || next == ' ' || next == '\t' || next == '\r' ||
                next == '\n' || next == '/') {
                const char *gt = memchr(lt + 1 + tlen, '>', (size_t)(end - (lt + 1 + tlen)));
                if (!gt) return NULL;
                if (tag_end_out) *tag_end_out = gt;
                return lt;
            }
        }
        p = lt + 1;
    }
    return NULL;
}

/* Extract attribute value (single or double quotes) inside an opening tag [tag_start, tag_end) */
static bool xml_get_attr(const char *tag_start, const char *tag_end, const char *attr_name,
                         char *out, size_t out_cap) {
    if (out && out_cap > 0) out[0] = '\0';
    size_t alen = strlen(attr_name);
    const char *p = tag_start;
    while (p < tag_end) {
        if ((size_t)(tag_end - p) > alen + 2 &&
            (p == tag_start || isspace((unsigned char)p[-1])) &&
            _strnicmp(p, attr_name, alen) == 0) {
            const char *q = p + alen;
            while (q < tag_end && isspace((unsigned char)*q)) ++q;
            if (q < tag_end && *q == '=') {
                ++q;
                while (q < tag_end && isspace((unsigned char)*q)) ++q;
                if (q < tag_end && (*q == '\'' || *q == '"')) {
                    char quote = *q++;
                    const char *val_end = memchr(q, quote, (size_t)(tag_end - q));
                    if (val_end) {
                        xml_unescape_copy(q, (size_t)(val_end - q), out, out_cap);
                        return true;
                    }
                }
            }
        }
        ++p;
    }
    return false;
}

/* Extract inner text of <tag_name ...>TEXT</tag_name> within [start, end) */
static bool xml_get_element_text(const char *start, const char *end, const char *tag_name,
                                 char *out, size_t out_cap) {
    if (out && out_cap > 0) out[0] = '\0';
    const char *gt = NULL;
    const char *open = xml_find_open_tag(start, end, tag_name, &gt);
    if (!open || !gt) return false;
    if (gt > open && gt[-1] == '/') return true; /* Self-closing empty tag */

    char close_pat[64];
    snprintf(close_pat, sizeof close_pat, "</%s>", tag_name);
    size_t clen = strlen(close_pat);

    const char *val_start = gt + 1;
    const char *p = val_start;
    while (p + clen <= end) {
        if (p[0] == '<' && p[1] == '/' && _strnicmp(p, close_pat, clen) == 0) {
            xml_unescape_copy(val_start, (size_t)(p - val_start), out, out_cap);
            return true;
        }
        ++p;
    }
    return false;
}

typedef struct {
    char name[48];
    char value[256];
} xml_data_kv;

enum { MAX_XML_DATA_KVS = 24 };

static size_t parse_event_data_kvs(const char *xml_start, const char *xml_end,
                                   xml_data_kv *kvs, size_t max_kvs) {
    size_t count = 0;
    const char *ed_gt = NULL;
    const char *ed_open = xml_find_open_tag(xml_start, xml_end, "EventData", &ed_gt);
    if (!ed_open || !ed_gt || (ed_gt > ed_open && ed_gt[-1] == '/')) return 0;

    const char *ed_close = xml_end;
    const char *scan = ed_gt + 1;
    while (scan + 12 <= xml_end) {
        if (scan[0] == '<' && scan[1] == '/' && _strnicmp(scan, "</EventData>", 12) == 0) {
            ed_close = scan;
            break;
        }
        ++scan;
    }

    const char *p = ed_gt + 1;
    while (p < ed_close && count < max_kvs) {
        const char *d_gt = NULL;
        const char *d_open = xml_find_open_tag(p, ed_close, "Data", &d_gt);
        if (!d_open || !d_gt) break;

        xml_data_kv *kv = &kvs[count];
        memset(kv, 0, sizeof *kv);
        xml_get_attr(d_open, d_gt, "Name", kv->name, sizeof kv->name);

        if (d_gt > d_open && d_gt[-1] == '/') {
            kv->value[0] = '\0';
            p = d_gt + 1;
            count++;
            continue;
        }

        const char *val_start = d_gt + 1;
        const char *d_close = NULL;
        const char *q = val_start;
        while (q + 7 <= ed_close) {
            if (q[0] == '<' && q[1] == '/' && _strnicmp(q, "</Data>", 7) == 0) {
                d_close = q;
                break;
            }
            ++q;
        }
        if (!d_close) break;

        xml_unescape_copy(val_start, (size_t)(d_close - val_start), kv->value, sizeof kv->value);
        count++;
        p = d_close + 7;
    }

    return count;
}

static const char *find_kv_by_name(const xml_data_kv *kvs, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) {
        if (kvs[i].name[0] && winkit_str_eq_ci(kvs[i].name, name) && kvs[i].value[0]) {
            return kvs[i].value;
        }
    }
    return NULL;
}

static const char *find_kv_or_pos(const xml_data_kv *kvs, size_t count,
                                  const char *name, size_t pos_idx) {
    const char *named = name ? find_kv_by_name(kvs, count, name) : NULL;
    if (named) return named;
    if (pos_idx < count && kvs[pos_idx].value[0]) return kvs[pos_idx].value;
    return NULL;
}

static bool parse_u64_auto(const char *s, uint64_t *out) {
    if (!s || !out) return false;
    while (*s && isspace((unsigned char)*s)) ++s;
    if (!*s) return false;
    char *endp = NULL;
    int base = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
    unsigned long long v = strtoull(s, &endp, base);
    if (endp == s) return false;
    *out = (uint64_t)v;
    return true;
}

/* Parse BugCheck 1001 string like "0x00000116 (0xffff..., 0xffff..., 0x0, 0x0)" */
static bool parse_bugcheck_param_string(const char *s, uint32_t *code_out,
                                        uint64_t *p1, uint64_t *p2,
                                        uint64_t *p3, uint64_t *p4) {
    if (!s || !s[0] || !code_out) return false;
    uint64_t vals[5] = { 0, 0, 0, 0, 0 };
    int found = 0;
    const char *p = s;
    while (*p && found < 5) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && isxdigit((unsigned char)p[2])) {
            char *endp = NULL;
            vals[found++] = (uint64_t)strtoull(p, &endp, 16);
            p = endp;
        } else {
            ++p;
        }
    }
    if (found == 0) {
        /* Fallback: plain decimal or hex at start */
        uint64_t v = 0;
        if (!parse_u64_auto(s, &v)) return false;
        vals[0] = v;
        found = 1;
    }
    *code_out = (uint32_t)vals[0];
    if (p1 && found > 1) *p1 = vals[1];
    if (p2 && found > 2) *p2 = vals[2];
    if (p3 && found > 3) *p3 = vals[3];
    if (p4 && found > 4) *p4 = vals[4];
    return true;
}

bool diag_parse_event_xml(const char *xml, diag_event_item *out) {
    if (!xml || !xml[0] || !out) return false;
    memset(out, 0, sizeof *out);

    size_t xml_len = strlen(xml);
    const char *xml_end = xml + xml_len;

    /* Store raw XML (truncated cleanly if larger than buffer) */
    snprintf(out->raw_xml, sizeof out->raw_xml, "%s", xml);

    /* Locate <System>...</System> */
    const char *sys_gt = NULL;
    const char *sys_open = xml_find_open_tag(xml, xml_end, "System", &sys_gt);
    if (!sys_open || !sys_gt) return false;
    const char *sys_end = xml_end;
    const char *scan = sys_gt + 1;
    while (scan + 9 <= xml_end) {
        if (scan[0] == '<' && scan[1] == '/' && _strnicmp(scan, "</System>", 9) == 0) {
            sys_end = scan;
            break;
        }
        ++scan;
    }

    /* Provider Name */
    const char *prov_gt = NULL;
    const char *prov_open = xml_find_open_tag(sys_gt + 1, sys_end, "Provider", &prov_gt);
    if (prov_open && prov_gt) {
        xml_get_attr(prov_open, prov_gt, "Name", out->provider, sizeof out->provider);
    }

    /* EventID */
    char num_buf[64] = { 0 };
    if (xml_get_element_text(sys_gt + 1, sys_end, "EventID", num_buf, sizeof num_buf)) {
        out->event_id = (uint32_t)strtoul(num_buf, NULL, 10);
    }

    /* Level (1=Critical, 2=Error, 3=Warning, 4=Info, 0=LogAlways->Info) */
    if (xml_get_element_text(sys_gt + 1, sys_end, "Level", num_buf, sizeof num_buf)) {
        unsigned long lv = strtoul(num_buf, NULL, 10);
        if (lv == 1) out->level = DIAG_LEVEL_CRITICAL;
        else if (lv == 2) out->level = DIAG_LEVEL_ERROR;
        else if (lv == 3) out->level = DIAG_LEVEL_WARNING;
        else out->level = DIAG_LEVEL_INFO;
    } else {
        out->level = DIAG_LEVEL_INFO;
    }

    /* TimeCreated SystemTime */
    const char *tc_gt = NULL;
    const char *tc_open = xml_find_open_tag(sys_gt + 1, sys_end, "TimeCreated", &tc_gt);
    if (tc_open && tc_gt) {
        char iso[64] = { 0 };
        if (xml_get_attr(tc_open, tc_gt, "SystemTime", iso, sizeof iso)) {
            diag_parse_iso8601_utc(iso, &out->timestamp, out->time_display, sizeof out->time_display);
        }
    }

    /* EventRecordID */
    if (xml_get_element_text(sys_gt + 1, sys_end, "EventRecordID", num_buf, sizeof num_buf)) {
        out->record_id = (uint64_t)strtoull(num_buf, NULL, 10);
    }

    /* Channel & Computer */
    xml_get_element_text(sys_gt + 1, sys_end, "Channel", out->channel, sizeof out->channel);
    xml_get_element_text(sys_gt + 1, sys_end, "Computer", out->computer, sizeof out->computer);

    snprintf(out->id, sizeof out->id, "%s:%llu",
             out->channel[0] ? out->channel : "Event",
             (unsigned long long)out->record_id);

    out->category = diag_classify_event(out->channel, out->provider, out->event_id);

    /* Parse EventData key-value pairs */
    xml_data_kv kvs[MAX_XML_DATA_KVS];
    size_t kv_count = parse_event_data_kvs(sys_end, xml_end, kvs, MAX_XML_DATA_KVS);

    /* Build formatted data_fields for Event Inspector */
    size_t dpos = 0;
    for (size_t i = 0; i < kv_count; ++i) {
        if (!kvs[i].value[0]) continue;
        int n = 0;
        if (kvs[i].name[0]) {
            n = snprintf(out->data_fields + dpos, sizeof out->data_fields - dpos,
                         "%s%s: %s", dpos > 0 ? "\n" : "", kvs[i].name, kvs[i].value);
        } else {
            n = snprintf(out->data_fields + dpos, sizeof out->data_fields - dpos,
                         "%sData[%zu]: %s", dpos > 0 ? "\n" : "", i, kvs[i].value);
        }
        if (n < 0 || (size_t)n >= sizeof out->data_fields - dpos) break;
        dpos += (size_t)n;
    }

    /* Synthesize rich human-readable summaries for well-known Windows diagnostics events */
    if (winkit_str_eq_ci(out->provider, "Microsoft-Windows-Kernel-Power") && out->event_id == 41u) {
        const char *bc_str = find_kv_by_name(kvs, kv_count, "BugcheckCode");
        uint64_t bc_val = 0;
        if (bc_str && parse_u64_auto(bc_str, &bc_val)) {
            out->bugcheck_code = (uint32_t)bc_val;
        }
        const char *p1s = find_kv_by_name(kvs, kv_count, "BugcheckParameter1");
        const char *p2s = find_kv_by_name(kvs, kv_count, "BugcheckParameter2");
        const char *p3s = find_kv_by_name(kvs, kv_count, "BugcheckParameter3");
        const char *p4s = find_kv_by_name(kvs, kv_count, "BugcheckParameter4");
        if (p1s) parse_u64_auto(p1s, &out->bugcheck_param1);
        if (p2s) parse_u64_auto(p2s, &out->bugcheck_param2);
        if (p3s) parse_u64_auto(p3s, &out->bugcheck_param3);
        if (p4s) parse_u64_auto(p4s, &out->bugcheck_param4);

        if (out->bugcheck_code != 0) {
            const diag_bugcheck_desc *desc = diag_bugcheck_info(out->bugcheck_code);
            snprintf(out->summary, sizeof out->summary,
                     "Unexpected reboot after BugCheck 0x%08X (%s)",
                     out->bugcheck_code, desc ? desc->name : "UNKNOWN_BUGCHECK");
        } else {
            snprintf(out->summary, sizeof out->summary,
                     "System rebooted without cleanly shutting down first (power loss, freeze, or hard reset)");
        }
    } else if (winkit_str_eq_ci(out->provider, "EventLog") && out->event_id == 6008u) {
        const char *t_str = find_kv_or_pos(kvs, kv_count, NULL, 0);
        const char *d_str = find_kv_or_pos(kvs, kv_count, NULL, 1);
        if (t_str && d_str) {
            snprintf(out->summary, sizeof out->summary,
                     "Previous system shutdown at %s on %s was unexpected", t_str, d_str);
        } else {
            snprintf(out->summary, sizeof out->summary,
                     "Previous system shutdown was unexpected");
        }
    } else if ((winkit_str_eq_ci(out->provider, "Microsoft-Windows-WER-SystemErrorReporting") ||
                winkit_str_eq_ci(out->provider, "BugCheck")) && out->event_id == 1001u) {
        const char *bc_str = find_kv_or_pos(kvs, kv_count, "param1", 0);
        if (!bc_str) bc_str = find_kv_by_name(kvs, kv_count, "BugcheckCode");
        const char *dmp_str = find_kv_or_pos(kvs, kv_count, "param2", 1);
        if (!dmp_str) dmp_str = find_kv_by_name(kvs, kv_count, "DumpFile");
        const char *rep_str = find_kv_or_pos(kvs, kv_count, "param3", 2);
        if (!rep_str) rep_str = find_kv_by_name(kvs, kv_count, "ReportId");

        if (bc_str) {
            parse_bugcheck_param_string(bc_str, &out->bugcheck_code,
                                        &out->bugcheck_param1, &out->bugcheck_param2,
                                        &out->bugcheck_param3, &out->bugcheck_param4);
        }
        if (dmp_str) snprintf(out->dump_file, sizeof out->dump_file, "%s", dmp_str);
        if (rep_str) snprintf(out->report_id, sizeof out->report_id, "%s", rep_str);

        const diag_bugcheck_desc *desc = diag_bugcheck_info(out->bugcheck_code);
        if (out->bugcheck_code != 0) {
            snprintf(out->summary, sizeof out->summary,
                     "BugCheck 0x%08X (%s)%s%s",
                     out->bugcheck_code,
                     desc ? desc->name : "UNKNOWN_BUGCHECK",
                     out->dump_file[0] ? " · Dump: " : "",
                     out->dump_file[0] ? out->dump_file : "");
        } else {
            snprintf(out->summary, sizeof out->summary,
                     "The computer rebooted from a bugcheck%s%s",
                     bc_str ? ": " : "", bc_str ? bc_str : "");
        }
    } else if (winkit_str_eq_ci(out->provider, "Application Error") && out->event_id == 1000u) {
        const char *app = find_kv_or_pos(kvs, kv_count, "AppName", 0);
        const char *mod = find_kv_or_pos(kvs, kv_count, "ModuleName", 3);
        const char *exc = find_kv_or_pos(kvs, kv_count, "ExceptionCode", 6);
        if (app) snprintf(out->fault_app, sizeof out->fault_app, "%s", app);
        if (mod) snprintf(out->fault_module, sizeof out->fault_module, "%s", mod);
        if (exc) snprintf(out->fault_exception, sizeof out->fault_exception, "%s", exc);

        if (app && mod && exc) {
            snprintf(out->summary, sizeof out->summary,
                     "Faulting app: %s · Module: %s · Exception: %s", app, mod, exc);
        } else if (app && mod) {
            snprintf(out->summary, sizeof out->summary,
                     "Faulting app: %s · Module: %s", app, mod);
        } else if (app) {
            snprintf(out->summary, sizeof out->summary, "Application crash: %s", app);
        } else {
            snprintf(out->summary, sizeof out->summary, "Application Error (Event 1000)");
        }
    } else if (winkit_str_eq_ci(out->provider, "Application Hang") && out->event_id == 1002u) {
        const char *app = find_kv_or_pos(kvs, kv_count, "AppName", 0);
        if (app) snprintf(out->fault_app, sizeof out->fault_app, "%s", app);
        if (app) {
            snprintf(out->summary, sizeof out->summary,
                     "Application %s stopped interacting with Windows and was closed", app);
        } else {
            snprintf(out->summary, sizeof out->summary, "Application hang detected (Event 1002)");
        }
    } else if (out->category == DIAG_CAT_HARDWARE_WHEA) {
        const char *comp = find_kv_by_name(kvs, kv_count, "ErrorSource");
        const char *apic = find_kv_by_name(kvs, kv_count, "ApicId");
        const char *dev = find_kv_by_name(kvs, kv_count, "PrimaryDeviceName");
        switch (out->event_id) {
        case 17u:
            snprintf(out->summary, sizeof out->summary,
                     "Corrected hardware error (PCIe / component)%s%s",
                     dev ? ": " : "", dev ? dev : "");
            break;
        case 18u:
            snprintf(out->summary, sizeof out->summary,
                     "Fatal processor hardware error (Machine Check)%s%s",
                     apic ? " · APIC ID " : "", apic ? apic : "");
            break;
        case 19u:
            snprintf(out->summary, sizeof out->summary,
                     "Corrected processor hardware error%s%s",
                     apic ? " · APIC ID " : "", apic ? apic : "");
            break;
        case 20u:
            snprintf(out->summary, sizeof out->summary,
                     "Fatal hardware error reported by WHEA%s%s",
                     comp ? " · Source " : "", comp ? comp : "");
            break;
        case 46u:
        case 47u:
            snprintf(out->summary, sizeof out->summary, "Hardware memory error detected by WHEA");
            break;
        default:
            snprintf(out->summary, sizeof out->summary,
                     "Hardware error event (WHEA ID %u)", out->event_id);
            break;
        }
    } else if (out->category == DIAG_CAT_DISK_NTFS) {
        const char *dev = find_kv_or_pos(kvs, kv_count, "DeviceName", 0);
        if (!dev) dev = find_kv_by_name(kvs, kv_count, "DriveName");
        switch (out->event_id) {
        case 7u:
            snprintf(out->summary, sizeof out->summary,
                     "Bad block detected on storage device%s%s",
                     dev ? ": " : "", dev ? dev : "");
            break;
        case 11u:
            snprintf(out->summary, sizeof out->summary,
                     "Storage controller error detected%s%s",
                     dev ? " on " : "", dev ? dev : "");
            break;
        case 51u:
            snprintf(out->summary, sizeof out->summary,
                     "Paging error during disk I/O operation%s%s",
                     dev ? " on " : "", dev ? dev : "");
            break;
        case 55u:
        case 98u:
            snprintf(out->summary, sizeof out->summary,
                     "NTFS file system structure corruption detected%s%s",
                     dev ? " on " : "", dev ? dev : "");
            break;
        case 129u:
            snprintf(out->summary, sizeof out->summary,
                     "Reset to storage device was issued (I/O timeout)%s%s",
                     dev ? ": " : "", dev ? dev : "");
            break;
        case 153u:
            snprintf(out->summary, sizeof out->summary,
                     "Disk I/O operation retried after timeout%s%s",
                     dev ? " on " : "", dev ? dev : "");
            break;
        case 157u:
            snprintf(out->summary, sizeof out->summary,
                     "Disk was surprise-removed%s%s",
                     dev ? ": " : "", dev ? dev : "");
            break;
        default:
            snprintf(out->summary, sizeof out->summary,
                     "%s storage event (ID %u)%s%s",
                     out->provider[0] ? out->provider : "Disk",
                     out->event_id, dev ? " · " : "", dev ? dev : "");
            break;
        }
    } else if (winkit_str_eq_ci(out->provider, "Service Control Manager")) {
        const char *svc = find_kv_or_pos(kvs, kv_count, "param1", 0);
        const char *p2 = find_kv_or_pos(kvs, kv_count, "param2", 1);
        switch (out->event_id) {
        case 7000u:
            snprintf(out->summary, sizeof out->summary,
                     "Service '%s' failed to start%s%s",
                     svc ? svc : "unknown", p2 ? ": " : "", p2 ? p2 : "");
            break;
        case 7001u:
            snprintf(out->summary, sizeof out->summary,
                     "Service '%s' depends on '%s' which failed to start",
                     svc ? svc : "unknown", p2 ? p2 : "unknown");
            break;
        case 7009u:
            snprintf(out->summary, sizeof out->summary,
                     "Timeout (%s ms) waiting for service '%s' to connect",
                     svc ? svc : "?", p2 ? p2 : "unknown");
            break;
        case 7023u:
            snprintf(out->summary, sizeof out->summary,
                     "Service '%s' terminated with error%s%s",
                     svc ? svc : "unknown", p2 ? ": " : "", p2 ? p2 : "");
            break;
        case 7031u:
        case 7034u:
            snprintf(out->summary, sizeof out->summary,
                     "Service '%s' terminated unexpectedly", svc ? svc : "unknown");
            break;
        default:
            snprintf(out->summary, sizeof out->summary,
                     "Service Control Manager event %u%s%s",
                     out->event_id, svc ? " · " : "", svc ? svc : "");
            break;
        }
    } else if (winkit_str_eq_ci(out->provider, "Display") && out->event_id == 4101u) {
        const char *drv = find_kv_or_pos(kvs, kv_count, NULL, 0);
        snprintf(out->summary, sizeof out->summary,
                 "Display driver %s stopped responding and recovered (TDR)",
                 drv ? drv : "(unknown)");
    } else if (winkit_str_eq_ci(out->provider, "Microsoft-Windows-Kernel-PnP") && out->event_id == 219u) {
        const char *drv = find_kv_by_name(kvs, kv_count, "DriverName");
        const char *dev = find_kv_by_name(kvs, kv_count, "DeviceName");
        snprintf(out->summary, sizeof out->summary,
                 "Driver %s failed to load%s%s",
                 drv ? drv : "(unknown)", dev ? " for " : "", dev ? dev : "");
    } else {
        /* Generic fallback: compact join of first 3 non-empty Data fields */
        size_t pos = 0;
        int added = 0;
        for (size_t i = 0; i < kv_count && added < 3; ++i) {
            if (!kvs[i].value[0]) continue;
            int n = 0;
            if (kvs[i].name[0]) {
                n = snprintf(out->summary + pos, sizeof out->summary - pos,
                             "%s%s=%s", added > 0 ? " · " : "", kvs[i].name, kvs[i].value);
            } else {
                n = snprintf(out->summary + pos, sizeof out->summary - pos,
                             "%s%s", added > 0 ? " · " : "", kvs[i].value);
            }
            if (n < 0 || (size_t)n >= sizeof out->summary - pos) break;
            pos += (size_t)n;
            added++;
        }
        if (added == 0) {
            snprintf(out->summary, sizeof out->summary, "%s (Event ID %u)",
                     out->provider[0] ? out->provider : "Windows Event", out->event_id);
        }
    }

    return true;
}

bool diag_event_to_bugcheck_crash(const diag_event_item *ev, diag_crash_item *out) {
    if (!ev || !out) return false;
    if (ev->event_id != 1001u) return false;
    if (!winkit_str_eq_ci(ev->provider, "Microsoft-Windows-WER-SystemErrorReporting") &&
        !winkit_str_eq_ci(ev->provider, "BugCheck")) {
        return false;
    }

    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "evbugcheck:%llu", (unsigned long long)ev->record_id);
    out->source = DIAG_CRASH_EVENTLOG_BUGCHECK;
    out->dump_format = DIAG_DUMP_NONE;
    out->bugcheck_code = ev->bugcheck_code;
    out->param1 = ev->bugcheck_param1;
    out->param2 = ev->bugcheck_param2;
    out->param3 = ev->bugcheck_param3;
    out->param4 = ev->bugcheck_param4;
    out->timestamp = ev->timestamp;
    snprintf(out->time_display, sizeof out->time_display, "%s", ev->time_display);
    snprintf(out->arch, sizeof out->arch, "—");

    if (ev->dump_file[0]) {
        snprintf(out->dump_path, sizeof out->dump_path, "%s", ev->dump_file);
        const char *slash = strrchr(ev->dump_file, '\\');
        snprintf(out->dump_filename, sizeof out->dump_filename, "%s",
                 (slash && slash[1]) ? slash + 1 : ev->dump_file);
    }
    if (ev->report_id[0]) {
        snprintf(out->report_id, sizeof out->report_id, "%s", ev->report_id);
    }
    snprintf(out->raw_note, sizeof out->raw_note,
             "Recorded in System Event Log (%s, Record #%llu).",
             ev->provider, (unsigned long long)ev->record_id);

    diag_crash_populate_bugcheck_meta(out);
    return true;
}

/* ---------------- Summary Computation ---------------- */

void diag_compute_summary(const diag_crash_list *crashes,
                          const diag_event_list *events,
                          bool memory_dmp_exists,
                          uint64_t memory_dmp_size,
                          diag_summary *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->memory_dmp_exists = memory_dmp_exists;
    out->memory_dmp_size = memory_dmp_size;
    snprintf(out->last_bsod_display, sizeof out->last_bsod_display, "None");

    if (crashes) {
        out->total_crashes = crashes->count;
        for (size_t i = 0; i < crashes->count; ++i) {
            const diag_crash_item *c = &crashes->items[i];
            if (c->source == DIAG_CRASH_MINIDUMP) {
                out->total_minidumps++;
            }
            if (c->timestamp > out->last_bsod_time) {
                out->last_bsod_time = c->timestamp;
                snprintf(out->last_bsod_display, sizeof out->last_bsod_display, "%s",
                         c->time_display[0] ? c->time_display : "Unknown");
                snprintf(out->last_bsod_name, sizeof out->last_bsod_name, "%s", c->bugcheck_name);
            } else if (out->last_bsod_time == 0 && i == 0 && c->time_display[0]) {
                snprintf(out->last_bsod_display, sizeof out->last_bsod_display, "%s", c->time_display);
                snprintf(out->last_bsod_name, sizeof out->last_bsod_name, "%s", c->bugcheck_name);
            }
        }
    }

    if (events) {
        out->total_events = events->count;
        for (size_t i = 0; i < events->count; ++i) {
            const diag_event_item *e = &events->items[i];
            if (e->level == DIAG_LEVEL_CRITICAL) out->critical_events++;
            else if (e->level == DIAG_LEVEL_ERROR) out->error_events++;
            else if (e->level == DIAG_LEVEL_WARNING) out->warning_events++;

            if (winkit_str_eq_ci(e->provider, "Microsoft-Windows-Kernel-Power") && e->event_id == 41u) {
                out->kp41_count++;
            }
            switch (e->category) {
            case DIAG_CAT_APP_CRASH:      out->app_crash_count++; break;
            case DIAG_CAT_DISK_NTFS:      out->disk_error_count++; break;
            case DIAG_CAT_HARDWARE_WHEA:  out->whea_count++; break;
            case DIAG_CAT_DRIVER_SERVICE: out->driver_service_count++; break;
            default: break;
            }
        }
    }
}

/* ---------------- Growable String Builder ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} diag_sb;

static void sb_init(diag_sb *sb, size_t initial_cap) {
    sb->buf = malloc(initial_cap);
    sb->len = 0;
    sb->cap = sb->buf ? initial_cap : 0;
    sb->oom = (sb->buf == NULL);
    if (sb->buf) sb->buf[0] = '\0';
}

static void sb_appendf(diag_sb *sb, const char *fmt, ...) {
    if (!sb || sb->oom) return;
    va_list ap;
    va_start(ap, fmt);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) return;

    size_t req = sb->len + (size_t)need + 1;
    if (req > sb->cap) {
        size_t next = sb->cap ? sb->cap * 2 : 512;
        while (next < req) next *= 2;
        char *p = realloc(sb->buf, next);
        if (!p) {
            sb->oom = true;
            return;
        }
        sb->buf = p;
        sb->cap = next;
    }

    va_start(ap, fmt);
    vsnprintf(sb->buf + sb->len, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    sb->len += (size_t)need;
}

static char *sb_detach(diag_sb *sb) {
    if (!sb) return NULL;
    if (sb->oom) {
        free(sb->buf);
        sb->buf = NULL;
        return NULL;
    }
    char *res = sb->buf;
    sb->buf = NULL;
    sb->len = 0;
    sb->cap = 0;
    return res;
}

/* ---------------- Clipboard & Report Serializers ---------------- */

char *diag_format_crash_clipboard(const diag_crash_item *c) {
    if (!c) return NULL;
    diag_sb sb;
    sb_init(&sb, 1024);

    char size_buf[32] = { 0 };
    winkit_format_bytes(c->dump_size_bytes, WINKIT_BYTES_DASH_ZERO, size_buf, sizeof size_buf);

    sb_appendf(&sb, "BSOD / Crash Report\n");
    sb_appendf(&sb, "===================\n");
    sb_appendf(&sb, "BugCheck:        %s (%s)\n", c->bugcheck_name, c->bugcheck_hex);
    sb_appendf(&sb, "Category:        %s\n", c->bugcheck_category[0] ? c->bugcheck_category : "—");
    sb_appendf(&sb, "Timestamp:       %s\n", c->time_display[0] ? c->time_display : "Unknown");
    sb_appendf(&sb, "Source:          %s (%s)\n",
               diag_crash_source_label(c->source), diag_dump_format_label(c->dump_format));
    if (c->probable_driver[0]) {
        sb_appendf(&sb, "Probable Driver: %s\n", c->probable_driver);
    }
    if (c->modules_list[0]) {
        sb_appendf(&sb, "Modules Found:   %s\n", c->modules_list);
    }
    sb_appendf(&sb, "Parameters:      0x%016llX, 0x%016llX, 0x%016llX, 0x%016llX\n",
               (unsigned long long)c->param1, (unsigned long long)c->param2,
               (unsigned long long)c->param3, (unsigned long long)c->param4);
    if (c->os_build > 0) {
        sb_appendf(&sb, "OS / Arch:       Build %u (%s, %u CPUs)\n",
                   c->os_build, c->arch[0] ? c->arch : "Unknown", c->num_processors);
    }
    if (c->dump_path[0]) {
        sb_appendf(&sb, "Dump Path:       %s (%s)\n", c->dump_path, size_buf);
    }
    if (c->report_id[0]) {
        sb_appendf(&sb, "WER Report ID:   %s\n", c->report_id);
    }
    if (c->bugcheck_summary[0]) {
        sb_appendf(&sb, "\nSummary:\n%s\n", c->bugcheck_summary);
    }
    if (c->bugcheck_advice[0]) {
        sb_appendf(&sb, "\nTroubleshooting Advice:\n%s\n", c->bugcheck_advice);
    }

    return sb_detach(&sb);
}

char *diag_format_event_clipboard(const diag_event_item *ev) {
    if (!ev) return NULL;
    diag_sb sb;
    sb_init(&sb, 1024);

    sb_appendf(&sb, "Windows Event Log Record\n");
    sb_appendf(&sb, "========================\n");
    sb_appendf(&sb, "Provider:   %s\n", ev->provider);
    sb_appendf(&sb, "Channel:    %s\n", ev->channel);
    sb_appendf(&sb, "Event ID:   %u (Record #%llu)\n",
               ev->event_id, (unsigned long long)ev->record_id);
    sb_appendf(&sb, "Level:      %s\n", diag_event_level_label(ev->level));
    sb_appendf(&sb, "Category:   %s\n", diag_event_category_label(ev->category));
    sb_appendf(&sb, "Timestamp:  %s\n", ev->time_display[0] ? ev->time_display : "Unknown");
    sb_appendf(&sb, "Computer:   %s\n", ev->computer[0] ? ev->computer : "—");
    sb_appendf(&sb, "Summary:    %s\n", ev->summary);
    if (ev->data_fields[0]) {
        sb_appendf(&sb, "\nEvent Data:\n%s\n", ev->data_fields);
    }

    return sb_detach(&sb);
}

char *diag_export_report_json(const diag_summary *summary,
                              const diag_crash_list *crashes,
                              const diag_event_list *events) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);

    /* Summary section */
    yyjson_mut_val *jsum = yyjson_mut_obj(doc);
    if (summary) {
        yyjson_mut_obj_add_uint(doc, jsum, "total_minidumps", summary->total_minidumps);
        yyjson_mut_obj_add_bool(doc, jsum, "memory_dmp_exists", summary->memory_dmp_exists);
        yyjson_mut_obj_add_uint(doc, jsum, "memory_dmp_size", summary->memory_dmp_size);
        yyjson_mut_obj_add_uint(doc, jsum, "total_crashes", summary->total_crashes);
        yyjson_mut_obj_add_strcpy(doc, jsum, "last_bsod", summary->last_bsod_display);
        yyjson_mut_obj_add_strcpy(doc, jsum, "last_bsod_name", summary->last_bsod_name);
        yyjson_mut_obj_add_uint(doc, jsum, "kernel_power_41_count", summary->kp41_count);
        yyjson_mut_obj_add_uint(doc, jsum, "app_crash_count", summary->app_crash_count);
        yyjson_mut_obj_add_uint(doc, jsum, "disk_error_count", summary->disk_error_count);
        yyjson_mut_obj_add_uint(doc, jsum, "whea_count", summary->whea_count);
        yyjson_mut_obj_add_uint(doc, jsum, "driver_service_count", summary->driver_service_count);
        yyjson_mut_obj_add_uint(doc, jsum, "total_events", summary->total_events);
        yyjson_mut_obj_add_uint(doc, jsum, "critical_events", summary->critical_events);
        yyjson_mut_obj_add_uint(doc, jsum, "error_events", summary->error_events);
        yyjson_mut_obj_add_uint(doc, jsum, "warning_events", summary->warning_events);
    }
    yyjson_mut_obj_add_val(doc, root, "summary", jsum);

    /* Crashes array */
    yyjson_mut_val *jcrashes = yyjson_mut_arr(doc);
    if (crashes) {
        for (size_t i = 0; i < crashes->count; ++i) {
            const diag_crash_item *c = &crashes->items[i];
            yyjson_mut_val *obj = yyjson_mut_obj(doc);
            char pbuf[24];

            yyjson_mut_obj_add_strcpy(doc, obj, "source", diag_crash_source_label(c->source));
            yyjson_mut_obj_add_strcpy(doc, obj, "format", diag_dump_format_label(c->dump_format));
            yyjson_mut_obj_add_strcpy(doc, obj, "timestamp", c->time_display);
            yyjson_mut_obj_add_strcpy(doc, obj, "bugcheck_hex", c->bugcheck_hex);
            yyjson_mut_obj_add_strcpy(doc, obj, "bugcheck_name", c->bugcheck_name);
            yyjson_mut_obj_add_strcpy(doc, obj, "category", c->bugcheck_category);

            snprintf(pbuf, sizeof pbuf, "0x%016llX", (unsigned long long)c->param1);
            yyjson_mut_obj_add_strcpy(doc, obj, "param1", pbuf);
            snprintf(pbuf, sizeof pbuf, "0x%016llX", (unsigned long long)c->param2);
            yyjson_mut_obj_add_strcpy(doc, obj, "param2", pbuf);
            snprintf(pbuf, sizeof pbuf, "0x%016llX", (unsigned long long)c->param3);
            yyjson_mut_obj_add_strcpy(doc, obj, "param3", pbuf);
            snprintf(pbuf, sizeof pbuf, "0x%016llX", (unsigned long long)c->param4);
            yyjson_mut_obj_add_strcpy(doc, obj, "param4", pbuf);

            yyjson_mut_obj_add_strcpy(doc, obj, "arch", c->arch);
            yyjson_mut_obj_add_uint(doc, obj, "os_build", c->os_build);
            yyjson_mut_obj_add_strcpy(doc, obj, "probable_driver", c->probable_driver);
            yyjson_mut_obj_add_strcpy(doc, obj, "modules", c->modules_list);
            yyjson_mut_obj_add_strcpy(doc, obj, "dump_path", c->dump_path);
            yyjson_mut_obj_add_uint(doc, obj, "dump_size_bytes", c->dump_size_bytes);
            yyjson_mut_obj_add_strcpy(doc, obj, "report_id", c->report_id);
            yyjson_mut_obj_add_strcpy(doc, obj, "summary", c->bugcheck_summary);
            yyjson_mut_obj_add_strcpy(doc, obj, "advice", c->bugcheck_advice);

            yyjson_mut_arr_append(jcrashes, obj);
        }
    }
    yyjson_mut_obj_add_val(doc, root, "crashes", jcrashes);

    /* Events array */
    yyjson_mut_val *jevents = yyjson_mut_arr(doc);
    if (events) {
        for (size_t i = 0; i < events->count; ++i) {
            const diag_event_item *e = &events->items[i];
            yyjson_mut_val *obj = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_strcpy(doc, obj, "channel", e->channel);
            yyjson_mut_obj_add_uint(doc, obj, "record_id", e->record_id);
            yyjson_mut_obj_add_uint(doc, obj, "event_id", e->event_id);
            yyjson_mut_obj_add_strcpy(doc, obj, "level", diag_event_level_label(e->level));
            yyjson_mut_obj_add_strcpy(doc, obj, "category", diag_event_category_label(e->category));
            yyjson_mut_obj_add_strcpy(doc, obj, "timestamp", e->time_display);
            yyjson_mut_obj_add_strcpy(doc, obj, "provider", e->provider);
            yyjson_mut_obj_add_strcpy(doc, obj, "computer", e->computer);
            yyjson_mut_obj_add_strcpy(doc, obj, "summary", e->summary);
            if (e->fault_app[0]) yyjson_mut_obj_add_strcpy(doc, obj, "fault_app", e->fault_app);
            if (e->fault_module[0]) yyjson_mut_obj_add_strcpy(doc, obj, "fault_module", e->fault_module);
            if (e->fault_exception[0]) yyjson_mut_obj_add_strcpy(doc, obj, "fault_exception", e->fault_exception);
            yyjson_mut_arr_append(jevents, obj);
        }
    }
    yyjson_mut_obj_add_val(doc, root, "events", jevents);

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    return json;
}

char *diag_export_report_markdown(const diag_summary *summary,
                                  const diag_crash_list *crashes,
                                  const diag_event_list *events) {
    diag_sb sb;
    sb_init(&sb, 4096);

    sb_appendf(&sb, "# WinKit Crash & Event Log Diagnostics Report\n\n");

    if (summary) {
        char mem_size[32] = { 0 };
        winkit_format_bytes(summary->memory_dmp_size, WINKIT_BYTES_DEFAULT, mem_size, sizeof mem_size);

        sb_appendf(&sb, "## Summary\n\n");
        sb_appendf(&sb, "- **Minidumps found:** %zu\n", summary->total_minidumps);
        if (summary->memory_dmp_exists) {
            sb_appendf(&sb, "- **MEMORY.DMP present:** Yes (%s)\n", mem_size);
        } else {
            sb_appendf(&sb, "- **MEMORY.DMP present:** No\n");
        }
        sb_appendf(&sb, "- **Last BSOD:** %s%s%s\n",
                   summary->last_bsod_display,
                   summary->last_bsod_name[0] ? " — " : "",
                   summary->last_bsod_name);
        sb_appendf(&sb, "- **Unexpected Shutdowns (Kernel-Power 41):** %zu\n", summary->kp41_count);
        sb_appendf(&sb, "- **Application Crashes (1000 / 1002):** %zu\n", summary->app_crash_count);
        sb_appendf(&sb, "- **Disk & NTFS Errors:** %zu\n", summary->disk_error_count);
        sb_appendf(&sb, "- **Hardware / WHEA Errors:** %zu\n", summary->whea_count);
        sb_appendf(&sb, "- **Driver & Service Failures:** %zu\n", summary->driver_service_count);
        sb_appendf(&sb, "- **Events Scanned:** %zu (%zu Critical, %zu Error, %zu Warning)\n\n",
                   summary->total_events, summary->critical_events,
                   summary->error_events, summary->warning_events);
    }

    sb_appendf(&sb, "## BSOD & Minidump Records (%zu)\n\n", crashes ? crashes->count : 0);
    if (!crashes || crashes->count == 0) {
        sb_appendf(&sb, "_No BSOD minidumps or BugCheck events found._\n\n");
    } else {
        for (size_t i = 0; i < crashes->count; ++i) {
            const diag_crash_item *c = &crashes->items[i];
            sb_appendf(&sb, "### %zu. %s (`%s`)\n", i + 1, c->bugcheck_name, c->bugcheck_hex);
            sb_appendf(&sb, "- **Time:** %s\n", c->time_display[0] ? c->time_display : "Unknown");
            sb_appendf(&sb, "- **Source:** %s (%s)\n",
                       diag_crash_source_label(c->source), diag_dump_format_label(c->dump_format));
            if (c->probable_driver[0]) {
                sb_appendf(&sb, "- **Probable Driver:** `%s`\n", c->probable_driver);
            }
            sb_appendf(&sb, "- **Parameters:** `0x%016llX`, `0x%016llX`, `0x%016llX`, `0x%016llX`\n",
                       (unsigned long long)c->param1, (unsigned long long)c->param2,
                       (unsigned long long)c->param3, (unsigned long long)c->param4);
            if (c->dump_path[0]) {
                sb_appendf(&sb, "- **Dump File:** `%s`\n", c->dump_path);
            }
            if (c->bugcheck_summary[0]) {
                sb_appendf(&sb, "- **Cause:** %s\n", c->bugcheck_summary);
            }
            if (c->bugcheck_advice[0]) {
                sb_appendf(&sb, "- **Advice:** %s\n", c->bugcheck_advice);
            }
            sb_appendf(&sb, "\n");
        }
    }

    sb_appendf(&sb, "## Critical & Error Event Log (%zu)\n\n", events ? events->count : 0);
    if (!events || events->count == 0) {
        sb_appendf(&sb, "_No Critical, Error, or Warning events captured._\n");
    } else {
        sb_appendf(&sb, "| Time | Level | Channel | ID | Provider | Summary |\n");
        sb_appendf(&sb, "|------|-------|---------|----|----------|---------|\n");
        for (size_t i = 0; i < events->count; ++i) {
            const diag_event_item *e = &events->items[i];
            sb_appendf(&sb, "| %s | %s | %s | %u | %s | %s |\n",
                       e->time_display[0] ? e->time_display : "—",
                       diag_event_level_label(e->level),
                       e->channel[0] ? e->channel : "—",
                       e->event_id,
                       e->provider[0] ? e->provider : "—",
                       e->summary[0] ? e->summary : "—");
        }
    }

    return sb_detach(&sb);
}
