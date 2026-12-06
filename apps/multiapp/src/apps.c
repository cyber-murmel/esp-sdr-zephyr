/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Runs one app per boot as an llext extension (doc/apps/multiapp-internals.md): loads it
 * into PSRAM, runs its constructors (include/multiapp/ext.h) and starts its
 * main() in a thread. Starting another app stops and unloads the running one and the modules the next
 * does not need and loads the rest, or reboots into it when the two boots are not compatible
 * (the "Unloading" part of the document).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/app_version.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/llext/buf_loader.h>
#include <zephyr/llext/llext.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_backend.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_uart.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/usb/usbd.h>

#include <esp_attr.h>
#include <esp_rom_sys.h>
#include <rom/cache.h>
#include <soc/soc.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#if defined(CONFIG_ESP_SDR_IEEE802154)
#include <esp_sdr/ieee154_esp_sdr.h>
#endif

#include <multiapp/multiapp.h>
#include <multiapp/stage.h>

#include "multiapp_build_id.h"

#include "app_crash.h"
#include "app_usb.h"
#include "apps.h"
#include "bank2.h"
#include "extsig.h"
#include "gitver.h"
#include "profile.h"
#include "runguard.h"

LOG_MODULE_REGISTER(multiapp, LOG_LEVEL_INF);

#if defined(CONFIG_LLEXT_EXEC_ALIAS)
/* One MMU table maps both buses: PSRAM at 0x3c000000 + x executes at 0x42000000 + x. */
#define IBUS_DBUS_OFFSET 0x06000000
#else
/* Code runs where it is written (ESP32-S31). */
#define IBUS_DBUS_OFFSET 0
#endif
#if defined(SOC_I_D_OFFSET)
#define MODULE_EXEC_OFFSET SOC_I_D_OFFSET
#else
#define MODULE_EXEC_OFFSET 0
#endif

/* Where a region's code runs. */
#if defined(CONFIG_LLEXT_EXEC_ALIAS)
#define EXEC_ADDR(ext, r) ((void *)((uintptr_t)(ext)->mem[r] + (ext)->mem_exec_offset[r]))
#else
#define EXEC_ADDR(ext, r) ((void *)(ext)->mem[r])
#endif

#define ROOTS_MAX       4
#define MODULES_MAX     8
#define REQUEST_MAGIC   0x6d617070U /* "mapp" */
#define TRIED_MAGIC     0x74726964U /* "trid": the boot that tried it has started */
#define REBOOT_DELAY_MS 100
/* How long an app's sample_usbd_init_device() waits for the host's USB (ext/usbd_prelude.h). */
#define USBD_WAIT_MS 10000

/* No init: at boot, zeroing what llext zeroes as needed would cost every boot its time. */
#if defined(CONFIG_HARVARD)
static ESP_SDR_DATA_F(BULK, instr_heap, NOINIT) uint8_t
	instr_heap[KB(CONFIG_MULTIAPP_INSTR_HEAP_KB)] __aligned(64);
static ESP_SDR_DATA_F(BULK, data_heap, NOINIT) uint8_t
	data_heap[KB(CONFIG_MULTIAPP_DATA_HEAP_KB)] __aligned(64);
#else
/* Code and data share their addresses, so one heap holds both. */
static ESP_SDR_DATA_F(BULK, ext_heap, NOINIT) uint8_t
	ext_heap[KB(CONFIG_MULTIAPP_INSTR_HEAP_KB + CONFIG_MULTIAPP_DATA_HEAP_KB)] __aligned(64);
#endif

/*
 * For the modules placed as a standalone image: their IRAM_ATTR code at the instruction
 * bus alias of its data bus address, as for PSRAM. The rest stays in the default heaps.
 */
static uint8_t module_heap_mem[CONFIG_MULTIAPP_MODULE_HEAP_SIZE]
	ESP_SDR_DATA_F(STATE, module_heap_mem, NOINIT) __aligned(16);
static struct k_heap module_heap;
/* What the high region has left: for the bss of the module that fills the ring's banks. */
static uint8_t module_high_mem[CONFIG_MULTIAPP_MODULE_HIGH_HEAP_SIZE] __aligned(16)
	ESP_SDR_DATA_F(STATE, module_high_mem, NOINIT);
static struct k_heap module_high_heap;
#if defined(MULTIAPP_BANK2)
/*
 * Dump bank 2 (the capture bank, esp_sdr_bank_s3.ld) as a second internal heap, for a boot whose
 * app asks (BANK2): a module that does not fit module_heap goes whole into it. Nothing else of
 * the image is there, and the SDR is told to stay off it (ext/sdr_up.c).
 */
static struct k_heap bank2_heap;
#endif

static const struct llext_region_heap region_heaps[][LLEXT_MEM_COUNT] = {
	[MULTIAPP_PLACE_INTERNAL] = {
		[LLEXT_MEM_TEXT_ALT] = {&module_heap, MODULE_EXEC_OFFSET},
		[LLEXT_MEM_DATA] = {&module_heap, 0},
		[LLEXT_MEM_BSS] = {&module_heap, 0},
	},
	[MULTIAPP_PLACE_INTERNAL_HIGH_BSS] = {
		[LLEXT_MEM_TEXT_ALT] = {&module_heap, MODULE_EXEC_OFFSET},
		[LLEXT_MEM_DATA] = {&module_heap, 0},
		[LLEXT_MEM_BSS] = {&module_high_heap, 0},
	},
};

#if defined(MULTIAPP_BANK2)
/* The same placements with the bank-2 heap in module_heap's place. */
static const struct llext_region_heap region_heaps_bank2[][LLEXT_MEM_COUNT] = {
	[MULTIAPP_PLACE_INTERNAL] = {
		[LLEXT_MEM_TEXT_ALT] = {&bank2_heap, MODULE_EXEC_OFFSET},
		[LLEXT_MEM_DATA] = {&bank2_heap, 0},
		[LLEXT_MEM_BSS] = {&bank2_heap, 0},
	},
	[MULTIAPP_PLACE_INTERNAL_HIGH_BSS] = {
		[LLEXT_MEM_TEXT_ALT] = {&bank2_heap, MODULE_EXEC_OFFSET},
		[LLEXT_MEM_DATA] = {&bank2_heap, 0},
		[LLEXT_MEM_BSS] = {&module_high_heap, 0},
	},
};
#endif

/* The modules this boot has loaded, in the order they came. */
static struct {
	const struct multiapp_embedded *def;
	struct llext *ext;
	const char *source;
	/* Its constructors have run (and so its destructors must). */
	bool up;
} modules[MODULES_MAX];
static size_t module_count;

/* PSRAM like the app's data on the S3 (place.h): internal RAM is kept for the dump banks. On the S31
 * the attribute places nothing in PSRAM, so the stack is internal, as the stream needs. */
static Z_KERNEL_STACK_DEFINE_IN(app_stack, CONFIG_MULTIAPP_STACK_SIZE,
				ESP_SDR_DATA_F(STACK, app_stack, NOINIT));
static struct k_thread app_thread;

static ESP_SDR_DATA(BULK, loader) struct llext_buf_loader loader;
static struct llext *loaded;
static const struct multiapp_embedded *loaded_def;
static const struct multiapp_info *loaded_info;
static const char *loaded_source; /* "file" or "built-in" */
/* The app's main() waits for multiapp_usb_up(). */
static bool main_held;
#if defined(CONFIG_APP_USB_MSG_HOOK)
/* The app's USB message callback (ext/usbd_prelude.h): a pointer into the app, dropped with it. */
static usbd_msg_cb_t app_msg_cb;
/* How many of its calls are in progress (app_usb_msg()). */
static atomic_t app_msg_users;
#endif

/* What this host's apps carry in their trailers (buildid.py). */
static const uint8_t build_id[] = MULTIAPP_BUILD_ID;

/*
 * The app's file, read whole before llext sees it (drive.c): the top of PSRAM, above the shared
 * heap the linker reserves (multiapp_bank0.ld checks there is room), so that it is one block with
 * what multiapp_psram_spare() hands out.
 */
extern char _ext_ram_start[], _ext_ram_heap_start[];
#define FILE_BUF_SIZE KB(CONFIG_MULTIAPP_FILE_MAX_KB)
#define PSRAM_TOP     ((uintptr_t)_ext_ram_start + CONFIG_ESP_SPIRAM_SIZE)
#define FILE_BUF      ((uint8_t *)(PSRAM_TOP - FILE_BUF_SIZE))
static const struct shell_static_entry *roots[ROOTS_MAX];
static size_t root_count;

/* The app for the next boot and how far its boot got; survives a software reset. */
static RTC_NOINIT_ATTR struct {
	uint32_t magic;
	char name[24];
	uint32_t step;
} request;

enum boot_step {
	STEP_REQUESTED,
	STEP_LOADING,
	STEP_CONSTRUCTORS,
	STEP_MAIN,
	STEP_RUNNING,
	/* It did not load and said so, as with a file from another build: safe to try again. */
	STEP_REFUSED,
};

static const char *const step_names[] = {"requested", "loading", "constructors", "main",
					 "running", "refused"};

/* What the previous boot left: the request it tried and the step it reached. */
static char tried_name[sizeof(request.name)];
static uint32_t tried_step;
static bool tried;

/* This boot's app, from a request or CONFIG_MULTIAPP_AUTOSTART, and its USB profile. */
static char boot_name[sizeof(request.name)];
static uint32_t usb_profile;
static int boot_ret;
/* How long it took: the modules it needs, with the radio coming up, then the app itself. */
static uint32_t modules_ms, app_ms;

/* The classes a boot of @p app registers: its own and the drive where an endpoint is left (profile.h). */
static uint32_t profile_of(const struct multiapp_embedded *app)
{
	return multiapp_usb_profile(app->usb, IS_ENABLED(CONFIG_USBD_MSC_CLASS));
}

/*
 * Internal RAM for one user per boot: the boot's app if it has buffers there
 * (ESP_SDR_HIGH_BUF_DEFINE(), exports.py), else the 802.15.4 driver.
 */
uint8_t multiapp_area[CONFIG_MULTIAPP_AREA_SIZE] __aligned(16)
	ESP_SDR_DATA_F(STATE, multiapp_area, NOINIT);
static const struct multiapp_embedded *area_app;
/* Whoever has loaded with buffers in the area (an AREA app, the wifi module): one per boot. */
static const struct multiapp_embedded *area_owner;

/* The area's owner takes it as it loads; a second one would overlay the first's buffers. */
static int area_claim(const struct multiapp_embedded *def)
{
	if (!def->area) {
		return 0;
	}
	if (area_owner != NULL && area_owner != def) {
		LOG_ERR("%s: the area is %s's already (one owner per boot)", def->name,
			area_owner->name);
		return -EBUSY;
	}
	area_owner = def;
	return 0;
}

/* No region of a loaded extension may lie in the area, whoever owns it (a loader placement bug). */
static int area_check(const char *name, const struct llext *ext)
{
	uintptr_t start_address = (uintptr_t)multiapp_area, end_address = start_address + sizeof(multiapp_area);

	for (int i = 0; i < LLEXT_MEM_COUNT; i++) {
		uintptr_t address = (uintptr_t)ext->mem[i];

		if (ext->mem[i] != NULL && ext->mem_size[i] != 0 && address < end_address &&
		    address + ext->mem_size[i] > start_address) {
			LOG_ERR("%s: region %d (%p, %zu bytes) is in the area", name, i,
				ext->mem[i], (size_t)ext->mem_size[i]);
			return -EFAULT;
		}
	}
	return 0;
}
/* The boot's app, if it has bank 2 for the modules (BANK2). */
static const struct multiapp_embedded *bank2_app;

/* Whether this boot keeps the SDR off dump bank 2 (ext/sdr_up.c asks). */
bool multiapp_bank2_reserved(void)
{
	return bank2_app != NULL;
}

#if defined(CONFIG_ESP_SDR_IEEE802154_HIGH_RAM_APP)
void *ieee154_esp_sdr_high_ram(size_t size)
{
	if (area_app != NULL || area_owner != NULL || size > sizeof(multiapp_area)) {
		return NULL;
	}
	return multiapp_area;
}
#endif

extern int do_device_init(const struct device *dev);

/* Before the devices: the area's user and the USB profile follow the boot's app. */
static int boot_pick(void)
{
	const struct multiapp_embedded *app;

	if (request.magic == TRIED_MAGIC) {
		/* The boot that tried an app ended before "multiapp run" or a reset: report it. */
		tried = true;
		tried_step = request.step;
		memcpy(tried_name, request.name, sizeof(tried_name));
		tried_name[sizeof(tried_name) - 1] = '\0';
		request.magic = 0;
	}
	if (request.magic == REQUEST_MAGIC) {
		request.magic = TRIED_MAGIC;
		request.step = STEP_REQUESTED;
		memcpy(boot_name, request.name, sizeof(boot_name));
		boot_name[sizeof(boot_name) - 1] = '\0';
	} else if (!(tried && tried_step < STEP_RUNNING &&
		     strcmp(tried_name, CONFIG_MULTIAPP_AUTOSTART) == 0)) {
		/* Tried like a request, so one that died before running is skipped once. */
		strncpy(boot_name, CONFIG_MULTIAPP_AUTOSTART, sizeof(boot_name) - 1);
		if (boot_name[0] != '\0') {
			request.magic = TRIED_MAGIC;
			request.step = STEP_REQUESTED;
			memcpy(request.name, boot_name, sizeof(request.name));
		}
	}
	app = multiapp_embedded_find(boot_name);
	usb_profile = app != NULL ? profile_of(app) : MULTIAPP_USB_MSC;
	area_app = app != NULL && app->area ? app : NULL;
	bank2_app = app != NULL && app->bank2 ? app : NULL;
	return 0;
}
SYS_INIT(boot_pick, PRE_KERNEL_1, 0);

static int heaps_init(void)
{
	k_heap_init(&module_heap, module_heap_mem, sizeof(module_heap_mem));
	k_heap_init(&module_high_heap, module_high_mem, sizeof(module_high_mem));
#if defined(MULTIAPP_BANK2)
	if (bank2_app != NULL) {
		k_heap_init(&bank2_heap, BANK2_START,
			    BANK2_SIZE);
	}
#endif
#if defined(CONFIG_HARVARD)
	return llext_heap_init_harvard_exec(instr_heap, sizeof(instr_heap), data_heap,
					    sizeof(data_heap), IBUS_DBUS_OFFSET);
#else
	return llext_heap_init(ext_heap, sizeof(ext_heap));
#endif
}
SYS_INIT(heaps_init, APPLICATION, 0);

#if DT_HAS_COMPAT_STATUS_OKAY(espressif_esp32_usb_otg_hs)
/* A high-speed controller (ESP32-S31) has each class in its high-speed configuration too. */
#define CLASS_DROP_HS(ctx, name)                                                                   \
	do {                                                                                       \
		if (usbd_caps_speed(ctx) == USBD_SPEED_HS) {                                       \
			(void)usbd_unregister_class(ctx, name, USBD_SPEED_HS, 1);                  \
		}                                                                                  \
	} while (false)
#else
#define CLASS_DROP_HS(ctx, name)
#endif

/* Only the boot's app's classes: the OTG controller has too few IN endpoints for all. */
void app_usb_classes(struct usbd_context *ctx)
{
	if (IS_ENABLED(CONFIG_USBD_CDC_NCM_CLASS) && (usb_profile & MULTIAPP_USB_NCM) == 0U) {
		(void)usbd_unregister_class(ctx, "cdc_ncm_0", USBD_SPEED_FS, 1);
		CLASS_DROP_HS(ctx, "cdc_ncm_0");
	}
	if ((usb_profile & MULTIAPP_USB_VENDOR) == 0U) {
		(void)usbd_unregister_class(ctx, "esp_sdr_usb", USBD_SPEED_FS, 1);
		CLASS_DROP_HS(ctx, "esp_sdr_usb");
	}
	if (IS_ENABLED(CONFIG_USBD_MSC_CLASS)) {
		if ((usb_profile & MULTIAPP_USB_MSC) == 0U) {
			(void)usbd_unregister_class(ctx, "msc_0", USBD_SPEED_FS, 1);
			CLASS_DROP_HS(ctx, "msc_0");
		} else if ((usb_profile & MULTIAPP_USB_OWN_DISKS) == 0U) {
			/* The drive is on the bus: the device's own use of the volume hides it from the PC. */
			multiapp_drive_msc_set(true);
		}
	}
}

void multiapp_shell_register(const struct shell_static_entry *root)
{
	if (root_count == ARRAY_SIZE(roots)) {
		LOG_ERR("no room for root command %s", root->syntax);
		return;
	}
	roots[root_count++] = root;
}

void multiapp_shell_unregister(const struct shell_static_entry *root)
{
	for (size_t i = 0; i < root_count; i++) {
		if (roots[i] == root) {
			roots[i] = roots[--root_count];
			return;
		}
	}
}

static const struct shell_static_entry *root_find(const char *name)
{
	for (size_t i = 0; i < root_count; i++) {
		if (strcmp(roots[i]->syntax, name) == 0) {
			return roots[i];
		}
	}
	return NULL;
}

const struct multiapp_embedded *multiapp_embedded_find(const char *name)
{
	for (size_t i = 0; i < multiapp_embedded_count; i++) {
		if (strcmp(multiapp_embedded[i].name, name) == 0) {
			return &multiapp_embedded[i];
		}
	}
	return NULL;
}

/* llext wrote the code through the data bus, and the ESP cache driver has no icache ops. */
static void sync_text(const struct llext *ext)
{
	uintptr_t text = (uintptr_t)ext->mem[LLEXT_MEM_TEXT];
	size_t size = ext->mem_size[LLEXT_MEM_TEXT];

	/* A kernel whose code is all IRAM_ATTR has no PSRAM text: no cache range to hand the ROM. */
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	if (size != 0U) {
		Cache_WriteBack_Addr(text, size);
		Cache_Invalidate_Addr(text + IBUS_DBUS_OFFSET, size);
	}
#else
	/* One data cache, an instruction cache per core; the fast code needs the fence alone. */
	if (size != 0U) {
		Cache_WriteBack_Addr(CACHE_MAP_L1_DCACHE, text, size);
		Cache_Invalidate_Addr(CACHE_MAP_L1_ICACHE_MASK, text, size);
	}
	__asm__ volatile("fence.i" ::: "memory");
#endif
}

/* Record how far this boot's app got, until the next "multiapp run" or reset. */
static void boot_step(enum boot_step step)
{
	if (request.magic == TRIED_MAGIC) {
		request.step = step;
	}
}

/*
 * An app whose main() never returns is "running" once main() has run for
 * CONFIG_MULTIAPP_RUNNING_AFTER_MS: the mark is made only if this app is still the one that started
 * (nothing has unloaded it or started another since, which cancel or re-arm the guard) and the record
 * is still at main.
 */
static struct runguard running_guard;

static void running_mark(void)
{
	if (loaded != NULL && loaded_info != NULL && request.magic == TRIED_MAGIC &&
	    request.step == STEP_MAIN) {
		boot_step(STEP_RUNNING);
	}
}

static int running_setup(void)
{
	runguard_init(&running_guard, running_mark);
	return 0;
}
SYS_INIT(running_setup, APPLICATION, 1);

/* main() has started: begin the wait. */
static void running_arm(void)
{
	if (CONFIG_MULTIAPP_RUNNING_AFTER_MS > 0) {
		runguard_arm(&running_guard, CONFIG_MULTIAPP_RUNNING_AFTER_MS);
	}
}

static void app_main(void *p1, void *p2, void *p3)
{
	int (*entry)(void) = p1;
	int ret;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	ret = entry();
	boot_step(STEP_RUNNING);
	LOG_INF("%s: main returned %d", loaded_info->name, ret);
}

/*
 * The ELF size and stack of an app file whose trailer holds (apptrail.py); else -errno. @p magic
 * tells an app's file from a kernel's, whose "stack" is its placement.
 */
static int check_trailer(const char *name, const char *source, const uint8_t *data, size_t len,
			 uint32_t magic, size_t *elf_size, uint32_t *stack_need)
{
	struct multiapp_trailer trailer;
	int sig = multiapp_sig_check(name, source, data, &len);

	if (sig != 0) {
		return sig;
	}
	if (len < sizeof(trailer)) {
		LOG_ERR("%s (%s): %zu bytes, no trailer", name, source, len);
		return -ENOEXEC;
	}
	memcpy(&trailer, data + len - sizeof(trailer), sizeof(trailer));
	if (trailer.magic != magic || trailer.elf_size != len - sizeof(trailer)) {
		LOG_ERR("%s (%s): no trailer for %zu bytes", name, source, len);
		return -ENOEXEC;
	}
	if (crc32_ieee(data, trailer.elf_size) != trailer.crc32) {
		LOG_ERR("%s (%s): CRC mismatch", name, source);
		return -EBADMSG;
	}
	BUILD_ASSERT(sizeof(build_id) == sizeof(trailer.build_id));
	if (memcmp(trailer.build_id, build_id, sizeof(build_id)) != 0) {
		LOG_ERR("%s (%s): built for host %02x%02x%02x%02x, this is %02x%02x%02x%02x", name,
			source, trailer.build_id[0], trailer.build_id[1], trailer.build_id[2], trailer.build_id[3],
			build_id[0], build_id[1], build_id[2], build_id[3]);
		return -ENOEXEC;
	}
	*elf_size = trailer.elf_size;
	*stack_need = trailer.stack_size;
	return 0;
}

/* Read the app's file and check its trailer: 0, or -errno with the bytes read (or the error)
 * in @p read_bytes.
 */
static int read_checked(const struct multiapp_embedded *app, ssize_t *read_bytes, size_t *elf_size,
			uint32_t *stack_need)
{
	*read_bytes = multiapp_drive_status() == 0 ? multiapp_drive_read(app->name, FILE_BUF, FILE_BUF_SIZE)
					  : multiapp_drive_status();
	if (*read_bytes < 0) {
		return (int)*read_bytes;
	}
	return check_trailer(app->name, "file", FILE_BUF, *read_bytes, MULTIAPP_TRAILER_MAGIC, elf_size,
			     stack_need);
}

/* Read one extension, from its file if the volume has a good one, and load it. */
static int load_extension(const struct multiapp_embedded *app, struct llext **ext,
			  const char **source, uint32_t *stack_need)
{
	struct llext_load_param param = LLEXT_LOAD_PARAM_DEFAULT;
	const uint8_t *data;
	size_t elf_size;
	ssize_t read_bytes;
	int ret;

	ret = read_checked(app, &read_bytes, &elf_size, stack_need);
	if ((ret == -EBADMSG || ret == -ENOEXEC || ret == -EIO || ret == -EINVAL) &&
	    multiapp_drive_on_bus()) {
		/* The PC may be copying the file, or the FAT is half written: once more after a pause. */
		k_msleep(DRIVE_RETRY_MS);
		ret = read_checked(app, &read_bytes, &elf_size, stack_need);
	}
	if (ret == 0) {
		data = FILE_BUF;
		*source = "file";
	} else if (app->elf != NULL &&
		   check_trailer(app->name, "built-in", app->elf, app->size,
				 MULTIAPP_TRAILER_MAGIC, &elf_size, stack_need) == 0) {
		if (read_bytes != -ENOENT && read_bytes != -ENODEV) {
			LOG_WRN("%s: the file is not usable (%d), the built-in copy runs",
				app->name, (int)read_bytes);
		}
		data = app->elf;
		*source = "built-in";
	} else {
		LOG_ERR("%s: no usable file (%d)%s", app->name, (int)read_bytes,
			app->elf != NULL ? " or built-in copy" : "");
		return read_bytes < 0 ? (int)read_bytes : -ENOEXEC;
	}
	if (app->place != MULTIAPP_PLACE_PSRAM) {
		param.region_heaps = region_heaps[app->place];
		param.text_alt_section = ".module_fast";
#if defined(CONFIG_SOC_SERIES_ESP32S31)
		/* The app that does not capture lives in group 3; the radio module stays in group 0 */
		if (bank2_app == app && !app->module) {
			param.region_heaps = region_heaps_bank2[app->place];
		}
#endif
	}
	/*
	 * Temporary, so llext copies every region: in place, it would not relocate
	 * .got.loc, as .rela.dyn names no target section.
	 */
	loader = (struct llext_buf_loader)LLEXT_TEMPORARY_BUF_LOADER(data, elf_size);
	ret = llext_load(&loader.loader, app->name, ext, &param);
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	if (ret == -ENOMEM && bank2_app != NULL && app->module &&
	    app->place != MULTIAPP_PLACE_PSRAM) {
		/* module_heap is full: llext freed what it took, the module goes into bank 2. */
		LOG_INF("%s: module_heap is full, loading into dump bank 2", app->name);
		param.region_heaps = region_heaps_bank2[app->place];
		loader = (struct llext_buf_loader)LLEXT_TEMPORARY_BUF_LOADER(data, elf_size);
		ret = llext_load(&loader.loader, app->name, ext, &param);
	}
#endif
	if (ret != 0) {
		LOG_ERR("%s: load failed (%d)", app->name, ret);
		*ext = NULL;
		return ret;
	}
	ret = area_check(app->name, *ext);
	if (ret != 0) {
		llext_unload(ext);
		*ext = NULL;
		return ret;
	}
	sync_text(*ext);
	return 0;
}

/* What a module's devices and SYS_INIT entries do at boot (ext/module_devices.c). */
static int module_init_table(const struct multiapp_embedded *def, struct llext *ext)
{
	const struct multiapp_init_table *table;
	int result = 0;

	if (!def->devices) {
		return 0;
	}
	/* Without this check, a lost table leaves devices that never initialized. */
	table = llext_find_sym(&ext->exp_tab, "multiapp_init_table");
	if (table == NULL || table->start == table->end) {
		LOG_ERR("%s: no init table", def->name);
		return -ENOENT;
	}
	for (const struct init_entry *entry = table->start; entry < table->end; entry++) {
		int ret = entry->dev != NULL ? do_device_init(entry->dev) : entry->init_fn();

		if (ret != 0) {
			LOG_ERR("%s: init failed (%d)", def->name, ret);
			result = result != 0 ? result : ret;
		}
	}
	return result;
}

static const struct device *table_find(const struct llext *ext, const char *name)
{
	const struct multiapp_init_table *table =
		llext_find_sym(&ext->exp_tab, "multiapp_init_table");

	if (table == NULL) {
		return NULL;
	}
	for (const struct init_entry *entry = table->start; entry < table->end; entry++) {
		if (entry->dev != NULL && strcmp(entry->dev->name, name) == 0) {
			return entry->dev;
		}
	}
	return NULL;
}

/* A device of a loaded module or app, which the kernel's own lookup cannot see. */
const struct device *multiapp_device_get_binding(const char *name)
{
	const struct device *dev = loaded != NULL ? table_find(loaded, name) : NULL;

	for (size_t i = 0; dev == NULL && i < module_count; i++) {
		dev = table_find(modules[i].ext, name);
	}
	if (dev != NULL) {
		return device_is_ready(dev) ? dev : NULL;
	}
	return device_get_binding(name);
}

/* Where a region's code runs, and whether @p addr is inside one of @p ext's regions. */
static bool ext_has(const struct llext *ext, uintptr_t addr)
{
	for (int i = 0; i < LLEXT_MEM_COUNT; i++) {
		uintptr_t start_address = (uintptr_t)ext->mem[i];
		size_t size = ext->mem_size[i];

		if (ext->mem[i] == NULL || size == 0U) {
			continue;
		}
		if (addr >= start_address && addr < start_address + size) {
			return true;
		}
#if defined(CONFIG_LLEXT_EXEC_ALIAS)
		start_address += ext->mem_exec_offset[i];
		if (addr >= start_address && addr < start_address + size) {
			return true;
		}
#endif
	}
	return false;
}

/* An app's hook by name, refused (NULL, logged) if it lies outside the extension's regions. */
static void *ext_hook(const struct llext *ext, const char *name)
{
	const void *hook = llext_find_sym(&ext->exp_tab, name);

	if (hook != NULL && !ext_has(ext, (uintptr_t)hook)) {
		LOG_ERR("%s: not inside the extension (%p), not called", name, hook);
		return NULL;
	}
	return (void *)hook;
}

#if defined(CONFIG_THREAD_MONITOR)
#define SWEEP_MAX 16

struct sweep {
	const struct llext *ext;
	k_tid_t found[SWEEP_MAX];
	size_t count;
};

static void sweep_one(const struct k_thread *thread, void *data)
{
	struct sweep *sweep_state = data;

	if (thread == k_current_get() || sweep_state->count == SWEEP_MAX) {
		return;
	}
	/* The thread, its stack or its entry function is in the extension. */
	if (ext_has(sweep_state->ext, (uintptr_t)thread) ||
	    ext_has(sweep_state->ext, (uintptr_t)thread->stack_info.start) ||
	    ext_has(sweep_state->ext, (uintptr_t)thread->entry.pEntry)) {
		sweep_state->found[sweep_state->count++] = (k_tid_t)thread;
	}
}

/*
 * What an extension's own stop (multiapp_app_stop(), multiapp_module_down()) and its destructors left
 * running: a thread in its regions is aborted. It is the last resort: such a thread may hold a lock
 * of the host's, so the extensions end theirs cleanly first and this logs what it finds.
 */
static void threads_sweep(const char *name, const struct llext *ext)
{
	struct sweep sweep_state = {.ext = ext};

	k_thread_foreach_unlocked(sweep_one, &sweep_state);
	for (size_t i = 0; i < sweep_state.count; i++) {
		LOG_WRN("%s: thread %s still runs, aborted", name,
			k_thread_name_get(sweep_state.found[i]) != NULL ? k_thread_name_get(sweep_state.found[i])
							       : "(unnamed)");
		k_thread_abort(sweep_state.found[i]);
	}
}
#else
static void threads_sweep(const char *name, const struct llext *ext)
{
	ARG_UNUSED(name);
	ARG_UNUSED(ext);
}
#endif /* CONFIG_THREAD_MONITOR */

/* Shell roots in @p ext's regions: its destructors took theirs off, a failed start's did not. */
static void roots_drop(const struct llext *ext)
{
	for (size_t i = 0; i < root_count;) {
		if (ext_has(ext, (uintptr_t)roots[i])) {
			roots[i] = roots[--root_count];
		} else {
			i++;
		}
	}
}

#if defined(CONFIG_MULTIAPP_STAGES)
static bool stage_in_ext(const void *obj, void *ext)
{
	return ext_has(ext, (uintptr_t)obj);
}

/* Stages in @p ext's data: its destructors unregistered theirs, a failed start's did not. */
static void stages_drop(const struct llext *ext)
{
	multiapp_stage_forget(stage_in_ext, (void *)ext);
}
#else
static void stages_drop(const struct llext *ext)
{
	ARG_UNUSED(ext);
}
#endif

/*
 * Unload one extension, an app or a module (the same steps for the one-kernel swap of
 * doc/apps/multiapp-internals.md): its destructors, what it left running, its shell roots, then
 * the regions. @p constructors_ran: its constructors have run, so its destructors must.
 * llext_unload() counts down even when the extension is in use, so the count is checked first: -EBUSY if another
 * extension imports from this one (an app with a kernel loaded: the kernel goes first, src/stage.c).
 * Whatever refers into it must be gone before this is called.
 */
static int ext_unload(const char *name, struct llext **ext, bool constructors_ran)
{
	struct llext *target = *ext;

	if (target->use_count != 1U) {
		LOG_ERR("%s: %u users, not unloaded", name, target->use_count - 1U);
		return -EBUSY;
	}
	if (constructors_ran) {
		(void)llext_teardown(target);
	}
	threads_sweep(name, target);
	roots_drop(target);
	stages_drop(target);
	return llext_unload(ext);
}

#if defined(CONFIG_MULTIAPP_STAGES)
/*
 * A hot-swap kernel (include/multiapp/stage.h, src/stage.c): a small extension loaded into the
 * running app from a file image, under a name of its own each time (llext knows an extension by
 * name, and a second load of a name only counts a user). It may import from the host, the app and
 * the extension that holds its stage (the app, or the module that defined it: the 802.15.4
 * driver's tx_gen), nothing else: a symbol found in another loaded extension would make a dependency
 * whose use count guards the wrong thing (llext also drops the ones past LLEXT_MAX_DEPENDENCIES
 * silently), so any other dependency is refused. exports.py check-kernel makes the same check at
 * build time against the library multiapp_kernel(... APP <extension>) names.
 */
static unsigned int kernel_seq;

static int kernel_check_deps(const struct multiapp_kernel *k, const char *stage)
{
	for (int i = 0; i < LLEXT_MAX_DEPENDENCIES && k->ext->dependency[i] != NULL; i++) {
		const struct llext *dep = k->ext->dependency[i];

		if (dep != loaded && !multiapp_stage_owned_by(stage, dep, ext_has)) {
			LOG_ERR("%s: imports from extension %s: a kernel may import only from the "
				"host, from the app and from the extension that holds its stage %s "
				"(exports.py checks that at build time)", k->name, dep->name, stage);
			return -ENOEXEC;
		}
	}
	return 0;
}

static void kernel_fill(struct multiapp_kernel *k)
{
	const struct llext *ext = k->ext;

	k->text = EXEC_ADDR(ext, LLEXT_MEM_TEXT);
	k->text_size = ext->mem_size[LLEXT_MEM_TEXT];
	k->fast = EXEC_ADDR(ext, LLEXT_MEM_TEXT_ALT);
	k->fast_size = ext->mem_size[LLEXT_MEM_TEXT_ALT];
	k->data = ext->mem[LLEXT_MEM_DATA];
	k->data_size = ext->mem_size[LLEXT_MEM_DATA];
	k->bss = ext->mem[LLEXT_MEM_BSS];
	k->bss_size = ext->mem_size[LLEXT_MEM_BSS];
	k->rodata_size = ext->mem_size[LLEXT_MEM_RODATA];
	k->alloc_size = ext->alloc_size;
}

int multiapp_kernel_load(const char *name, const uint8_t *file, size_t len, const char *source,
			 struct multiapp_kernel *k)
{
	struct llext_load_param param = LLEXT_LOAD_PARAM_DEFAULT;
	const struct multiapp_kernel_desc *desc;
	size_t elf_size;
	uint32_t place;
	int ret;

	memset(k, 0, sizeof(*k));
	if (loaded == NULL || loaded_info == NULL) {
		LOG_ERR("kernel: no app is running to load it into");
		return -ENODEV;
	}
	(void)snprintf(k->name, sizeof(k->name), "ksw%u", ++kernel_seq);
	/* The signature (extsig.c) is checked under the kernel's own name, not the ksw<n> it loads as:
	 * a bad one fails the load and the stage keeps its function. */
	ret = check_trailer(name != NULL ? name : "", source, file, len, MULTIAPP_KTRAILER_MAGIC,
			    &elf_size, &place);
	if (ret != 0) {
		return ret;
	}
	if (place != MULTIAPP_PLACE_PSRAM && place != MULTIAPP_PLACE_INTERNAL) {
		LOG_ERR("%s (%s): placement %u is not one a kernel has", k->name, source, place);
		return -ENOEXEC;
	}
	if (place == MULTIAPP_PLACE_INTERNAL) {
		param.region_heaps = region_heaps[MULTIAPP_PLACE_INTERNAL];
		param.text_alt_section = ".module_fast";
	}
	loader = (struct llext_buf_loader)LLEXT_TEMPORARY_BUF_LOADER(file, elf_size);
	ret = llext_load(&loader.loader, k->name, &k->ext, &param);
	if (ret != 0) {
		LOG_ERR("%s (%s): load failed (%d)%s", k->name, source, ret,
			ret == -ENOMEM && place == MULTIAPP_PLACE_INTERNAL
				? ": module_heap has no room for an INTERNAL kernel"
				: "");
		k->ext = NULL;
		return ret < 0 ? ret : -EEXIST;
	}
	k->place = place;
	k->source = source;
	k->file_size = len;
	ret = area_check(k->name, k->ext);
	if (ret == 0) {
		sync_text(k->ext);
		/* Relocated at load: the descriptor is readable before the constructors run, and
		 * says which stage, hence whose extension, the dependencies may be. */
		desc = llext_find_sym(&k->ext->exp_tab, "multiapp_kernel");
		if (desc == NULL || !ext_has(k->ext, (uintptr_t)desc) ||
		    desc->magic != MULTIAPP_KERNEL_MAGIC || desc->stage == NULL ||
		    desc->sig_text == NULL || !ext_has(k->ext, (uintptr_t)desc->fn)) {
			LOG_ERR("%s: no usable descriptor (multiapp_kernel, MULTIAPP_KERNEL_DEFINE())",
				k->name);
			ret = -ENOEXEC;
		} else {
			ret = kernel_check_deps(k, desc->stage);
		}
	}
	if (ret == 0) {
		ret = llext_bringup(k->ext);
		k->up = true;
		if (ret != 0) {
			LOG_ERR("%s: constructors failed (%d)", k->name, ret);
		}
	}
	if (ret == 0) {
		k->desc = desc;
		k->fn = desc->fn;
		kernel_fill(k);
	}
	if (ret != 0) {
		(void)multiapp_kernel_unload(k);
	}
	return ret;
}

int multiapp_kernel_unload(struct multiapp_kernel *k)
{
	int ret;

	if (k->ext == NULL) {
		return 0;
	}
	ret = ext_unload(k->name, &k->ext, k->up);
	if (ret == 0) {
		k->ext = NULL;
		k->desc = NULL;
		k->fn = NULL;
	}
	return ret;
}
#endif /* CONFIG_MULTIAPP_STAGES */

static int load_modules(const struct multiapp_embedded *app);

/* One module, after the modules it needs, up and running; 0 at once if it is loaded already. */
static int module_load(const struct multiapp_embedded *def)
{
	struct llext *ext;
	uint32_t stack_need;
	int (*up)(void);
	int ret;

	for (size_t i = 0; i < module_count; i++) {
		if (modules[i].def == def) {
			return 0;
		}
	}
	ret = area_claim(def);
	if (ret != 0) {
		return ret;
	}
	ret = load_modules(def);
	if (ret != 0) {
		return ret;
	}
	if (module_count == ARRAY_SIZE(modules)) {
		LOG_ERR("%s: more than %d modules", def->name, MODULES_MAX);
		return -ENOMEM;
	}
	ret = load_extension(def, &modules[module_count].ext, &modules[module_count].source,
			     &stack_need);
	if (ret != 0) {
		return ret;
	}
	ext = modules[module_count].ext;
	modules[module_count].def = def;
	modules[module_count].up = false;
	module_count++;
	ret = llext_bringup(ext);
	if (ret != 0) {
		LOG_ERR("%s: constructors failed (%d)", def->name, ret);
		return ret;
	}
	modules[module_count - 1].up = true;
	ret = module_init_table(def, ext);
	if (ret != 0) {
		return ret;
	}
	up = llext_find_sym(&ext->exp_tab, "multiapp_module_up");
	if (up != NULL) {
		ret = up();
		if (ret != 0) {
			LOG_ERR("%s: up failed (%d)", def->name, ret);
			return ret;
		}
	}
	return 0;
}

/* The modules @p app needs, each after those it needs itself, up and running. */
static int load_modules(const struct multiapp_embedded *app)
{
	for (const char *const *req = app->requires; *req != NULL; req++) {
		const struct multiapp_embedded *def = multiapp_embedded_find(*req);
		int ret;

		if (def == NULL || !def->module) {
			LOG_ERR("%s: no module %s", app->name, *req);
			return -ENOENT;
		}
		ret = module_load(def);
		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

int multiapp_module_load(const char *name)
{
	const struct multiapp_embedded *def = multiapp_embedded_find(name);

	return def != NULL && def->module ? module_load(def) : -ENOENT;
}

/*
 * Cut the app off from what calls into it (its handlers by name for the vendor class, the USB
 * message hook), and wait until no call is inside it: its memory may go after this. Everything is
 * cleared first and then waited for, since the callers count themselves in before they read.
 * 0, or -EBUSY with the app as it was, loaded (a handler does not return, so its memory stays).
 */
static int app_cutoff(const struct multiapp_embedded *def)
{
	const struct multiapp_info *info = loaded_info;
	int ret = 0;

	__atomic_store_n(&loaded_info, NULL, __ATOMIC_SEQ_CST);
#if defined(CONFIG_APP_USB_MSG_HOOK)
	__atomic_store_n(&app_msg_cb, NULL, __ATOMIC_SEQ_CST);
	for (int waited_ms = 0; atomic_get(&app_msg_users) != 0; waited_ms++) {
		if (waited_ms == 1000) {
			LOG_ERR("%s: a USB message callback does not return", def->name);
			ret = -EBUSY;
			break;
		}
		k_msleep(1);
	}
#endif
	if (ret == 0) {
		ret = multiapp_osmosdr_drop();
		if (ret != 0) {
			LOG_ERR("%s: a USB handler does not return (%d)", def->name, ret);
		}
	}
	if (ret != 0) {
		__atomic_store_n(&loaded_info, info, __ATOMIC_SEQ_CST);
	}
	return ret;
}

/* The shell gives up the CDC-ACM port. USB has not started, so nobody is talking to it. */
static int console_take(void)
{
	const struct shell *sh = shell_backend_uart_get_ptr();

	int ret;

	shell_uninit(sh, NULL);
	ret = k_thread_join(sh->thread, K_SECONDS(1));
#if defined(CONFIG_SOC_SERIES_ESP32S31) && defined(CONFIG_LOG_BACKEND_UART) && DT_HAS_CHOSEN(zephyr_console) && \
	DT_HAS_CHOSEN(zephyr_shell_uart)
	/* The shell was on the console's UART (the UART build): the log must not print into the app's console */
	if (ret == 0 && DT_SAME_NODE(DT_CHOSEN(zephyr_shell_uart), DT_CHOSEN(zephyr_console))) {
		STRUCT_SECTION_FOREACH(log_backend, backend) {
			if (strcmp(backend->name, "log_backend_uart") == 0) {
				log_backend_disable(backend);
			}
		}
	}
#endif
	return ret;
}

/* The loaded extension's descriptor and main(), after the checks of its stack need and ABI:
 * 0, or -errno.
 */
static int entry_find(const char *name, uint32_t stack_need, size_t stack_bytes,
		      const struct multiapp_info **info, int (**entry)(void))
{
	if (stack_need > stack_bytes) {
		LOG_ERR("%s: needs a %u byte stack, the host has %zu (CONFIG_MULTIAPP_STACK_SIZE)",
			name, stack_need, stack_bytes);
		return -ENOMEM;
	}
	*info = llext_find_sym(&loaded->exp_tab, "multiapp_info");
	if (*info == NULL || (*info)->abi != MULTIAPP_ABI) {
		LOG_ERR("%s: built for ABI %d, the host has %u", name,
			*info != NULL ? (int)(*info)->abi : -1, MULTIAPP_ABI);
		return -ENOEXEC;
	}
	*entry = (*info)->main;
	if (*entry == NULL) {
		LOG_ERR("%s: no main()", name);
		return -ENOEXEC;
	}
	return 0;
}

int multiapp_start(const char *name)
{
	const struct multiapp_embedded *app = multiapp_embedded_find(name);
	const struct multiapp_info *info;
	int (*entry)(void);
	size_t stack;
	uint32_t stack_need, started;
	bool constructors_ran = false;
	int ret;

	if (app == NULL || app->module) {
		return -ENOENT;
	}
	if (loaded != NULL) {
		return -EBUSY;
	}
	boot_step(STEP_LOADING);
	started = k_uptime_get_32();
	ret = area_claim(app);
	if (ret == 0) {
		ret = load_modules(app);
	}
	if (ret != 0) {
		return ret;
	}
	modules_ms = k_uptime_get_32() - started;
	started = k_uptime_get_32();
	ret = load_extension(app, &loaded, &loaded_source, &stack_need);
	if (ret != 0) {
		loaded = NULL;
		return ret;
	}
	stack = K_THREAD_STACK_SIZEOF(app_stack);
	ret = entry_find(name, stack_need, stack, &info, &entry);
	if (ret != 0) {
		goto unload;
	}
	if (app->console) {
		ret = console_take();
		if (ret != 0) {
			LOG_ERR("%s: the shell keeps the console (%d)", name, ret);
			goto unload;
		}
	}
	loaded_info = info;
	boot_step(STEP_CONSTRUCTORS);
	loaded_def = app;
	ret = llext_bringup(loaded);
	if (ret != 0) {
		LOG_ERR("%s: constructors failed (%d)", name, ret);
		goto unload;
	}
	constructors_ran = true;
	/* A device that fails stays not ready, as in a standalone image: the app can still run. */
	(void)module_init_table(app, loaded);
	app_ms = k_uptime_get_32() - started;
	LOG_INF("%s (%s): %zu bytes of code at %p, starting main()", name, loaded_source,
		loaded->mem_size[LLEXT_MEM_TEXT],
		(void *)((uintptr_t)loaded->mem[LLEXT_MEM_TEXT] + IBUS_DBUS_OFFSET));
	boot_step(STEP_MAIN);
	k_thread_create(&app_thread, app_stack, stack, app_main, entry, NULL, NULL,
			CONFIG_MAIN_THREAD_PRIORITY, 0, app->console ? K_FOREVER : K_NO_WAIT);
	k_thread_name_set(&app_thread, info->name);
	main_held = app->console;
	if (!app->console) {
		running_arm();
	}
	return 0;

unload:
	/*
	 * Nothing of it has run yet but its constructors, so it can go, once the host's callbacks
	 * (the USB class may have looked up a handler since loaded_info was set) have left it.
	 */
	if (app_cutoff(app) != 0) {
		return -EBUSY;
	}
	loaded_def = NULL;
	ext_unload(app->name, &loaded, constructors_ran);
	loaded = NULL;
	return ret;
}

#if defined(CONFIG_APP_USB_DFU)
/*
 * Before a DFU download writes flash: the loaded app's own hook, by name
 * (wpan stops its radio, which keeps a CPU from taking flash stall requests).
 */
void app_usb_dfu_prepare(void)
{
	void (*prepare)(void);

	if (loaded == NULL) {
		return;
	}
	prepare = ext_hook(loaded, "app_usb_dfu_prepare");
	if (prepare != NULL) {
		prepare();
	}
}
#endif

static void reboot_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	sys_reboot(SYS_REBOOT_WARM);
}
static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_handler);

static void reboot_into(const char *name)
{
	request.magic = REQUEST_MAGIC;
	strncpy(request.name, name, sizeof(request.name) - 1);
	request.name[sizeof(request.name) - 1] = '\0';
	k_work_schedule(&reboot_work, K_MSEC(REBOOT_DELAY_MS));
}

#if defined(CONFIG_MULTIAPP_UNLOAD)
/* The app ends: its own stop hook, then main() returns and its thread with it. */
static int app_stop(void)
{
	int (*stop)(void) = ext_hook(loaded, "multiapp_app_stop");
	int ret;

	if (stop == NULL && llext_find_sym(&loaded->exp_tab, "multiapp_app_stop") != NULL) {
		return -EFAULT;
	}
	if (stop != NULL) {
		ret = stop();
		if (ret != 0) {
			LOG_ERR("%s: stop failed (%d)", loaded_def->name, ret);
			return ret;
		}
	}
	ret = k_thread_join(&app_thread, K_MSEC(CONFIG_MULTIAPP_STOP_TIMEOUT_MS));
	if (ret != 0) {
		LOG_ERR("%s: main() did not end (%d)", loaded_def->name, ret);
		return -EBUSY;
	}
	return 0;
}

/* Unload the running app; once main() has ended nothing of the host refers into it but these. */
static int app_unload(void)
{
	const struct multiapp_embedded *def = loaded_def;
	int ret;

	/* The next app is not this one: a mark that is due waits no longer. */
	runguard_cancel(&running_guard);
	ret = app_stop();

	if (ret != 0) {
		return ret;
	}
	/*
	 * Its kernels import from it (use count): they go first, back to the app's own functions. A
	 * thread of the app that its stop hook left running may be inside a kernel's function, and
	 * the kernel's memory goes next: such a thread is aborted before, as the unload of the app
	 * itself would after (a hook that cannot end its threads returns -EBUSY and the stop fails).
	 */
	if (multiapp_stage_has_kernels()) {
		threads_sweep(def->name, loaded);
	}
	ret = multiapp_stage_drop_kernels();
	if (ret != 0) {
		return ret;
	}
	/* An error leaves the app loaded and ended: the caller reboots. */
	ret = app_cutoff(def);
	if (ret != 0) {
		return ret;
	}
	loaded_def = NULL;
	if (area_owner == def) {
		area_owner = NULL;
	}
	area_app = NULL;
	ret = ext_unload(def->name, &loaded, true);
	loaded = NULL;
	return ret;
}

/* Unload one module that nothing else imports from (-EBUSY otherwise), wherever it is loaded. */
static int module_unload(size_t i)
{
	const struct multiapp_embedded *def = modules[i].def;
	int (*down)(void) = modules[i].up ? llext_find_sym(&modules[i].ext->exp_tab,
							   "multiapp_module_down")
					  : NULL;
	int ret;

	if (modules[i].ext->use_count != 1U) {
		LOG_ERR("%s: %u users, not unloaded", def->name, modules[i].ext->use_count - 1U);
		return -EBUSY;
	}
	ret = down != NULL ? down() : 0;
	if (ret != 0) {
		LOG_ERR("%s: down failed (%d)", def->name, ret);
		return ret;
	}
	ret = ext_unload(def->name, &modules[i].ext, modules[i].up);
	if (ret != 0) {
		return ret;
	}
	if (area_owner == def) {
		area_owner = NULL;
	}
	for (size_t k = i + 1; k < module_count; k++) {
		modules[k - 1] = modules[k];
	}
	module_count--;
	return 0;
}

int multiapp_module_unload(const char *name)
{
	for (size_t i = 0; i < module_count; i++) {
		if (strcmp(modules[i].def->name, name) == 0) {
			return module_unload(i);
		}
	}
	return -ENOENT;
}

/* Unload modules from the newest down until @p keep are left. */
static int modules_unload_to(size_t keep)
{
	while (module_count > keep) {
		int ret = module_unload(module_count - 1);

		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

/* The modules @p app needs in load order, without repeats: how many, or -errno. */
static int closure(const struct multiapp_embedded *app, const struct multiapp_embedded **out,
		   size_t count, size_t max)
{
	for (const char *const *req = app->requires; *req != NULL; req++) {
		const struct multiapp_embedded *def = multiapp_embedded_find(*req);
		bool have = false;
		int ret;

		if (def == NULL || !def->module) {
			return -ENOENT;
		}
		for (size_t i = 0; i < count; i++) {
			have = have || out[i] == def;
		}
		if (have) {
			continue;
		}
		ret = closure(def, out, count, max);
		if (ret < 0) {
			return ret;
		}
		count = ret;
		if (count == max) {
			return -ENOMEM;
		}
		out[count++] = def;
	}
	return count;
}

/*
 * Replace what runs by @p app without a reboot: the loaded app goes, so do the modules the next
 * boot needs another way (the ones after the first that differs, as the next boot would load them),
 * then the next app loads with what is left. The caller checked that the boots are compatible; an
 * error leaves what is loaded (nothing of the app, perhaps modules) and the caller reboots.
 */
static int multiapp_switch(const struct multiapp_embedded *app)
{
	const struct multiapp_embedded *want[MODULES_MAX];
	bool bank2_flip = (bank2_app != NULL) != app->bank2;
	size_t keep = 0;
	int closure_count, ret;

	closure_count = closure(app, want, 0, ARRAY_SIZE(want));
	if (closure_count < 0) {
		return closure_count;
	}
	if (loaded != NULL) {
		ret = app_unload();
		if (ret != 0) {
			return ret;
		}
	}
	/* What the SDR learned at load (bank 2 reserved) is not redone for a kept module. */
	while (!bank2_flip && keep < module_count && keep < (size_t)closure_count &&
	       modules[keep].def == want[keep]) {
		keep++;
	}
	ret = modules_unload_to(keep);
	if (ret != 0) {
		return ret;
	}
#if defined(MULTIAPP_BANK2)
	if (bank2_flip) {
		struct sys_memory_stats heap_stats;

		/* Nothing is loaded now: what is left in the bank-2 heap is a leak. */
		if (bank2_app != NULL &&
		    sys_heap_runtime_stats_get(&bank2_heap.heap, &heap_stats) == 0 &&
		    heap_stats.allocated_bytes != 0U) {
			LOG_WRN("bank 2: %zu bytes still allocated", heap_stats.allocated_bytes);
		}
		bank2_app = app->bank2 ? app : NULL;
		if (bank2_app != NULL) {
			k_heap_init(&bank2_heap, BANK2_START,
				    BANK2_SIZE);
		}
	}
#endif
	area_app = app->area ? app : NULL;
	strncpy(boot_name, app->name, sizeof(boot_name) - 1);
	boot_name[sizeof(boot_name) - 1] = '\0';
	request.magic = TRIED_MAGIC;
	strncpy(request.name, app->name, sizeof(request.name) - 1);
	request.name[sizeof(request.name) - 1] = '\0';
	ret = multiapp_start(app->name);
	boot_ret = ret;
	return ret;
}

/*
 * Whether going from what runs to @p app needs no reboot: the USB descriptors and the classes
 * the host registered stay as they were (the same profile; the drive, which the PC may hold, is the
 * host's and stays up through the switch, except where the app brought its own disks), and nobody
 * wants the console, which the shell gives up for good.
 */
static bool switch_ok(const struct multiapp_embedded *app)
{
	if (app->console || profile_of(app) != usb_profile) {
		return false;
	}
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	/*
	 * TCM group 3 is the capture bank (the dump engine's) in one boot and the host's bank2_heap in
	 * another (src/bank2.h): changing hands takes a reboot, which stops the diagnostic bus and its
	 * DMA (reboot_s31.c) and starts the radio module, heap and engine from scratch. Today only
	 * osmosdr has BANK2 and it has USB classes the others lack, so the profile test above
	 * decides the same; this keeps it so if an app with the same classes gets the flag.
	 */
	if ((bank2_app != NULL) != app->bank2) {
		return false;
	}
#endif
	if (loaded != NULL && (loaded_def == NULL || loaded_def->console ||
			       (usb_profile & MULTIAPP_USB_OWN_DISKS) != 0U)) {
		/* No def: an app that failed to unload, which only a reboot replaces. */
		return false;
	}
	return true;
}
#endif /* CONFIG_MULTIAPP_UNLOAD */

int multiapp_request(const char *name)
{
	const struct multiapp_embedded *app = multiapp_embedded_find(name);

	if (app == NULL) {
		return -ENOENT;
	}
	if (app->module) {
		return -EINVAL;
	}
#if defined(CONFIG_MULTIAPP_UNLOAD)
	if (switch_ok(app)) {
		int ret;

		/*
		 * A fault during the switch resets into the app asked for: multiapp_switch()
		 * replaces this with the tried record once the old app is gone.
		 */
		request.magic = REQUEST_MAGIC;
		strncpy(request.name, name, sizeof(request.name) - 1);
		request.name[sizeof(request.name) - 1] = '\0';
		ret = multiapp_switch(app);

		if (ret == 0) {
			return 0;
		}
		LOG_ERR("%s: switching in place failed (%d), rebooting into it", name, ret);
	}
#else
	if (loaded == NULL && profile_of(app) == usb_profile && (!app->area || area_app == app) &&
	    (!app->bank2 || bank2_app == app) && !app->console) {
		return multiapp_start(name);
	}
#endif
	/*
	 * USB enumerates once, the area has one user per boot (a boot with the app on the console
	 * or another USB profile), and the shell this runs on gives up the port before an app that
	 * wants it starts.
	 */
	reboot_into(name);
	return 1;
}

bool multiapp_boot(void)
{
	int ret;

	if (boot_name[0] == '\0') {
		return false;
	}
	ret = multiapp_start(boot_name);
	if (ret != 0) {
		boot_step(STEP_REFUSED);
		LOG_ERR("%s: not started (%d)", boot_name, ret);
		/* USB has not started: it comes up without the app's classes, with the drive. */
		usb_profile = MULTIAPP_USB_MSC;
	} else if ((usb_profile & MULTIAPP_USB_OWN_DISKS) != 0U) {
		multiapp_drive_app_disks();
	}
	/* Before the shell is open: "multiapp info" tells. */
	boot_ret = ret;
	return ret == 0;
}

#if defined(CONFIG_APP_USB_MSG_HOOK)
/* ext/usbd_prelude.h: the app's sample_usbd_init_device() and usbd_enable(). */

struct usbd_context *multiapp_usbd(usbd_msg_cb_t msg_cb)
{
	struct usbd_context *ctx;

	/* The app's main() may start before the host's USB does (src/main.c). */
	for (int waited_ms = 0; (ctx = app_usb_context()) == NULL && waited_ms < USBD_WAIT_MS;
	     waited_ms += 10) {
		k_msleep(10);
	}
	__atomic_store_n(&app_msg_cb, msg_cb, __ATOMIC_SEQ_CST);
	return ctx;
}

int multiapp_usbd_enable(struct usbd_context *ctx)
{
	ARG_UNUSED(ctx);
	/* The host enables the device. */
	return 0;
}

void app_usb_msg(struct usbd_context *ctx, const struct usbd_msg *msg)
{
	usbd_msg_cb_t callback;

	/* Counted, so that an unload waits for a callback that is inside the app. */
	atomic_inc(&app_msg_users);
	callback = __atomic_load_n(&app_msg_cb, __ATOMIC_SEQ_CST);
	if (callback != NULL) {
		callback(ctx, msg);
	}
	atomic_dec(&app_msg_users);
}
#endif

void multiapp_usb_up(void)
{
	if (main_held) {
		main_held = false;
		k_thread_start(&app_thread);
		running_arm();
	}
}

void *multiapp_psram_spare(size_t *size)
{
	*size = PSRAM_TOP - (uintptr_t)_ext_ram_heap_start;
	return _ext_ram_heap_start;
}

void *multiapp_app_fn(const char *name)
{
	/* app_unload() clears it first: from then on no handler of the app is handed out. */
	const struct multiapp_info *info = __atomic_load_n(&loaded_info, __ATOMIC_SEQ_CST);

	return info != NULL && loaded != NULL ? (void *)llext_find_sym(&loaded->exp_tab, name) : NULL;
}

/* The host main()'s stack use, measured as it returns, and the CPU that started USB. */
static size_t main_used, main_size;
static int main_cpu = -1;

void multiapp_note_main_stack(void)
{
	main_cpu = arch_curr_cpu()->id;
#if defined(CONFIG_INIT_STACKS) && defined(CONFIG_THREAD_STACK_INFO)
	size_t unused;

	if (k_thread_stack_space_get(k_current_get(), &unused) == 0) {
		main_size = k_current_get()->stack_info.size;
		main_used = main_size - unused;
	}
#endif
}

/* An app's app_usb_init() (include/multiapp/ext.h): the host's main() starts USB. */
int multiapp_ext_usb_init(void)
{
	return 0;
}

/*
 * Proxy roots: the apps' root commands by name, so the shell looks the same
 * as in the standalone app. The subcommands come from the loaded app's table.
 */
static void proxy_get(const char *name, size_t idx, struct shell_static_entry *entry)
{
	const struct shell_static_entry *root = root_find(name);
	const struct shell_static_entry *sub;

	entry->syntax = NULL;
	if (root == NULL || root->subcmd == NULL) {
		return;
	}
	sub = root->subcmd->entry;
	for (size_t i = 0; i <= idx; i++) {
		if (sub[i].syntax == NULL) {
			return;
		}
	}
	*entry = sub[idx];
}

static int proxy_cmd(const char *name, const struct shell *sh, size_t argc, char **argv)
{
	const struct shell_static_entry *root = root_find(name);

	if (root == NULL) {
		shell_error(sh, "%s: no loaded app has this command (multiapp list)", name);
		return -ENOEXEC;
	}
	if (root->handler == NULL) {
		if (argc > 1) {
			shell_error(sh, "%s: unknown parameter: %s", name, argv[1]);
		}
		shell_help(sh);
		return argc > 1 ? -EINVAL : SHELL_CMD_HELP_PRINTED;
	}
	/* As the shell checks a static root: mandatory counts the command, 0 checks nothing. */
	if (root->args.mandatory != 0 &&
	    (argc < root->args.mandatory ||
	     (root->args.optional != SHELL_OPT_ARG_CHECK_SKIP &&
	      argc > (size_t)root->args.mandatory + root->args.optional))) {
		shell_error(sh, "%s: wrong parameter count", name);
		return -EINVAL;
	}
	return root->handler(sh, argc, argv);
}

#define PROXY(_name)                                                                               \
	static void UTIL_CAT(proxy_get_, _name)(size_t idx, struct shell_static_entry *entry)      \
	{                                                                                          \
		proxy_get(STRINGIFY(_name), idx, entry);                                           \
	}                                                                                          \
	SHELL_DYNAMIC_CMD_CREATE(UTIL_CAT(proxy_sub_, _name), UTIL_CAT(proxy_get_, _name));        \
	static int UTIL_CAT(proxy_cmd_, _name)(const struct shell *sh, size_t argc, char **argv)  \
	{                                                                                          \
		return proxy_cmd(STRINGIFY(_name), sh, argc, argv);                                \
	}                                                                                          \
	SHELL_CMD_ARG_REGISTER(_name, &UTIL_CAT(proxy_sub_, _name),                                \
			       "Command of the loaded app (multiapp list)", UTIL_CAT(proxy_cmd_, _name), \
			       1, SHELL_OPT_ARG_CHECK_SKIP)

/* Every root command the apps register: hello, rfprobe, wpan, osmosdr and vrt_49_2, link, wifitest, coex, espnow. */
PROXY(hello);
PROXY(probe);
#if defined(CONFIG_SOC_SERIES_ESP32S3)
PROXY(wpan);
PROXY(sdr);
PROXY(link);
PROXY(ofdm);
#endif
#if defined(CONFIG_MULTIAPP_WIFI)
PROXY(wifi);
PROXY(coex);
PROXY(espnow);
#endif

static int cmd_list(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	for (size_t i = 0; i < multiapp_embedded_count; i++) {
		const struct multiapp_embedded *app = &multiapp_embedded[i];
		char built_in[24] = "     -";
		char file[40] = "";
		ssize_t size;
		bool same;

		if (multiapp_drive_file(app->name, &size, &same) == 0) {
			if (size < 0) {
				(void)snprintf(file, sizeof(file), ", no file (%d)", (int)size);
			} else {
				(void)snprintf(file, sizeof(file), ", file %zd bytes%s", size,
					       same || app->elf == NULL ? "" : " (differs)");
			}
		}
		if (app->elf != NULL) {
			(void)snprintf(built_in, sizeof(built_in), "%6zu bytes", app->size);
		}
		shell_print(sh, "%-12s %s%s%s%s", app->name, built_in, file,
			    app->module ? ", module" : "",
			    loaded_info != NULL && strcmp(loaded_info->name, app->name) == 0
				    ? ", running"
				    : "");
	}
	if (multiapp_drive_status() != 0) {
		shell_print(sh, "no FAT volume (%d)", multiapp_drive_status());
	}
	return 0;
}

static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	int ret = multiapp_request(argv[1]);

	ARG_UNUSED(argc);
	if (ret == -ENOENT) {
		shell_error(sh, "%s: no such app (multiapp list)", argv[1]);
	} else if (ret == -EINVAL) {
		shell_error(sh, "%s: a module, it loads with the apps that need it", argv[1]);
	} else if (ret == 1) {
		shell_print(sh, "%s: rebooting into it%s", argv[1],
			    (usb_profile & MULTIAPP_USB_MSC) != 0U
				    ? " (unmount the drive on the PC first, if it wrote to it)"
				    : "");
		ret = 0;
	} else if (ret != 0) {
		shell_error(sh, "%s: failed (%d)", argv[1], ret);
	} else {
		shell_print(sh, "%s: started", argv[1]);
	}
	return ret;
}

#if defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
/* The largest block a heap could hand out now, by trying: a heap's statistics have no such number. */
static size_t heap_largest(struct k_heap *heap, size_t free_bytes)
{
	size_t low_bytes = 0, high_bytes = free_bytes;

	while (high_bytes - low_bytes > 16U) {
		size_t mid = low_bytes + (high_bytes - low_bytes) / 2;
		void *block = k_heap_alloc(heap, mid, K_NO_WAIT);

		if (block != NULL) {
			k_heap_free(heap, block);
			low_bytes = mid;
		} else {
			high_bytes = mid;
		}
	}
	return low_bytes;
}

/*
 * One line per heap, in the form tmp/coex/t6soak.py reads: free and the largest free block
 * (fragmentation shows there first), used, the most ever used.
 */
static void heap_line(const struct shell *sh, const char *name, struct k_heap *heap)
{
	struct sys_memory_stats stats;

	if (sys_heap_runtime_stats_get(&heap->heap, &stats) != 0) {
		return;
	}
	shell_print(sh, "heap %s: free %zu largest %zu used %zu peak %zu", name, stats.free_bytes,
		    heap_largest(heap, stats.free_bytes), stats.allocated_bytes,
		    stats.max_allocated_bytes);
}
#else
#define heap_line(sh, name, heap)
#endif

#if defined(CONFIG_HARVARD) && defined(CONFIG_LLEXT_HEAP_DYNAMIC)
extern struct k_heap llext_instr_heap, llext_data_heap;
#endif
#if !defined(CONFIG_HARVARD) && defined(CONFIG_LLEXT_HEAP_DYNAMIC)
extern struct k_heap llext_heap;
#endif
#if CONFIG_HEAP_MEM_POOL_SIZE > 0
extern struct k_heap _system_heap;
#endif

static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	char ver[48];

	gitver_text(ver, sizeof(ver));
	shell_print(sh, "host %s, build %02x%02x%02x%02x", ver, build_id[0],
		    build_id[1], build_id[2], build_id[3]);
	if (main_size != 0U) {
		shell_print(sh, "host main: %zu of %zu bytes of stack used, USB started on CPU %d",
			    main_used, main_size, main_cpu);
	}
	if (boot_name[0] != '\0') {
		shell_print(sh, "boot: %s, start %d, USB profile 0x%x, modules %u ms, app %u ms",
			    boot_name, boot_ret, usb_profile, modules_ms, app_ms);
	}
	for (size_t i = 0; i < module_count; i++) {
		const struct llext *ext = modules[i].ext;

		shell_print(sh, "module %s (%s): text %zu at %p, fast %zu at %p, data %zu at %p, "
			    "bss %zu at %p, rodata %zu",
			    modules[i].def->name, modules[i].source,
			    ext->mem_size[LLEXT_MEM_TEXT], EXEC_ADDR(ext, LLEXT_MEM_TEXT),
			    ext->mem_size[LLEXT_MEM_TEXT_ALT], EXEC_ADDR(ext, LLEXT_MEM_TEXT_ALT),
			    ext->mem_size[LLEXT_MEM_DATA], ext->mem[LLEXT_MEM_DATA],
			    ext->mem_size[LLEXT_MEM_BSS], ext->mem[LLEXT_MEM_BSS],
			    ext->mem_size[LLEXT_MEM_RODATA]);
	}
	shell_print(sh, "uptime %lld ms", k_uptime_get());
	heap_line(sh, "module_heap", &module_heap);
	heap_line(sh, "module_high_heap", &module_high_heap);
#if defined(MULTIAPP_BANK2)
	if (bank2_app != NULL) {
		heap_line(sh, "bank2_heap", &bank2_heap);
	}
#endif
#if defined(CONFIG_HARVARD) && defined(CONFIG_LLEXT_HEAP_DYNAMIC)
	heap_line(sh, "psram_code", &llext_instr_heap);
	heap_line(sh, "psram_data", &llext_data_heap);
#endif
#if !defined(CONFIG_HARVARD) && defined(CONFIG_LLEXT_HEAP_DYNAMIC)
	heap_line(sh, "psram_ext", &llext_heap);
#endif
#if CONFIG_HEAP_MEM_POOL_SIZE > 0
	heap_line(sh, "kernel", &_system_heap);
#endif
	shell_print(sh, "area: owner %s, app %s", area_owner != NULL ? area_owner->name : "none",
		    area_app != NULL ? area_app->name : "none");
	if (loaded == NULL) {
		shell_print(sh, "no app loaded");
		return 0;
	}
	if (loaded_info == NULL) {
		/* An unload that failed half way: the next request reboots. */
		shell_print(sh, "an app is loaded but cut off, not running (the log has why)");
		return 0;
	}
	shell_print(sh, "%s (%s): text %zu at %p, data %zu, bss %zu, rodata %zu, %zu bytes in heaps",
		    loaded_info->name, loaded_source, loaded->mem_size[LLEXT_MEM_TEXT],
		    (void *)((uintptr_t)loaded->mem[LLEXT_MEM_TEXT] + IBUS_DBUS_OFFSET),
		    loaded->mem_size[LLEXT_MEM_DATA], loaded->mem_size[LLEXT_MEM_BSS],
		    loaded->mem_size[LLEXT_MEM_RODATA], loaded->alloc_size);
	for (size_t i = 0; i < root_count; i++) {
		shell_print(sh, "  command %s", roots[i]->syntax);
	}
	return 0;
}

/* What ended the previous boot, if it ended badly (lib/app_common app_crash.h). */
static int cmd_crash(const struct shell *sh, size_t argc, char **argv)
{
	size_t used, size;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "reset reason cpu0 %d cpu1 %d (esp_rom_get_reset_reason())",
		    (int)esp_rom_get_reset_reason(0), (int)esp_rom_get_reset_reason(1));
	if (tried) {
		shell_print(sh, "the boot into %s ended at step %s", tried_name,
			    tried_step < ARRAY_SIZE(step_names) ? step_names[tried_step] : "?");
	}
	if (app_usb_dfu_stack(&used, &size)) {
		shell_print(sh, "last DFU download: %zu of %zu bytes of the USB thread's stack used",
			    used, size);
	}
	if (!app_crash_print(sh)) {
		shell_print(sh, "no fatal error or watchdog reset recorded");
	}
	return 0;
}

#if defined(CONFIG_MULTIAPP_STAGES)
/* src/stage_shell.c */
extern const union shell_cmd_entry multiapp_stage_cmds;
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(app_cmds,
	SHELL_CMD(list, NULL, "The apps in this image", cmd_list),
	SHELL_CMD_ARG(run, NULL, "<name>: start an app (replaces the running one, reboots if it cannot)",
		      cmd_run, 2, 0),
	SHELL_CMD(info, NULL, "The loaded app", cmd_info),
	SHELL_CMD(crash, NULL, "What ended the previous boot", cmd_crash),
#if defined(CONFIG_MULTIAPP_STAGES)
	SHELL_CMD(stage, &multiapp_stage_cmds, "Hot-swap a stage of the running app", NULL),
#endif
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(multiapp, &app_cmds, "Apps run as extensions", NULL);
