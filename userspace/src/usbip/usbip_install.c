
#include "usbip.h"
#include "usbip_common.h"
#include "getopt.h"

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <newdev.h>
#include <io.h>

typedef enum {
	DRIVER_ROOT,
	DRIVER_VHCI_WDM,
	DRIVER_VHCI_UDE,
} drv_type_t;

typedef struct {
	const char	*name;
	const char	*inf_filename;
	const char	*hwid_inf_section;
	const char	*hwid_inf_key;
	const char	*hwid;
	const char	*device_id;
	const char	*devclass;
} drv_info_t;

static drv_info_t	drv_infos[] = {
	{ "root", "SWUSB.inf", "Standard.NTamd64", "SWUSB", "root\\SWUSB\0", "ROOT\\SWUSB\\root", "System" },
	{ "vhci(wdm)", "SWUSB.inf", "Standard.NTamd64", "SWUSB Virtual Host Controller", "SWUSB\\vhci", NULL, NULL },
	{ "vhci(ude)", "usbip_vhci_ude.inf", "Standard.NTamd64", "usbip-win VHCI(ude)", "root\\vhci_ude", "ROOT\\USB\\0000", "USB" }
};

static BOOL	only_wdm, only_ude, force;
static DWORD	install_last_error;

void
usbip_install_usage(void)
{
	printf(
"usage: usbip install\n"
"    install usbip VHCI drivers\n"
"    -w, --wdm    install only wdm version\n"
"    -u, --ude    install only ude version\n"
"    -f, --force  install forcefully\n"
);
}

void
usbip_uninstall_usage(void)
{
	printf(
"usage: usbip uninstall\n"
"    uninstall usbip VHCI drivers\n"
"    -w, --wdm    uninstall only wdm version\n"
"    -u, --ude    uninstall only ude version\n"
"    -f, --force  uninstall forcefully\n"
);
}

static char *
get_abs_path(const char *fname)
{
	char	fpathbuf[MAX_PATH];
	char	exe_path[MAX_PATH];
	char	*sep;

	if (GetModuleFileName(NULL, exe_path, MAX_PATH) == 0) {
		dbg("failed to get a executable path");
		return NULL;
	}
	if ((sep = strrchr(exe_path, '\\')) == NULL) {
		dbg("invalid executanle path: %s", exe_path);
		return NULL;
	}
	*sep = '\0';
	snprintf(fpathbuf, MAX_PATH, "%s\\%s", exe_path, fname);
	return _strdup(fpathbuf);
}

static BOOL
is_exist_fname(const char *fname)
{
	char	*fpath;
	BOOL	exist = FALSE;

	fpath = get_abs_path(fname);
	if (_access(fpath, 0) == 0)
		exist = TRUE;
	free(fpath);
	return exist;
}

static char *
get_source_inf_path(drv_info_t *pinfo)
{
	return get_abs_path(pinfo->inf_filename);
}

static BOOL
is_wdm_swusb_pinfo(drv_info_t *pinfo)
{
	return pinfo->inf_filename && _stricmp(pinfo->inf_filename, "SWUSB.inf") == 0;
}

static char *
get_windows_inf_path(const char *inf_name)
{
	char	windir[MAX_PATH];
	char	path[MAX_PATH];

	if (inf_name == NULL)
		return NULL;
	if (strchr(inf_name, '\\') != NULL)
		return _strdup(inf_name);
	if (GetWindowsDirectory(windir, MAX_PATH) == 0)
		return NULL;
	snprintf(path, MAX_PATH, "%s\\inf\\%s", windir, inf_name);
	return _strdup(path);
}

static BOOL
inf_has_hwid(HINF hinf, drv_info_t *pinfo)
{
	INFCONTEXT	ctx;
	char	hwid[128];
	DWORD	reqsize;

	if (!SetupFindFirstLine(hinf, pinfo->hwid_inf_section, NULL, &ctx))
		return FALSE;
	do {
		if (SetupGetStringField(&ctx, 2, hwid, sizeof(hwid), &reqsize) &&
				_stricmp(hwid, pinfo->hwid) == 0)
			return TRUE;
	} while (SetupFindNextLine(&ctx, &ctx));
	return FALSE;
}

static BOOL
inf_field_iequals(HINF hinf, const char *section, const char *key, const char *expected)
{
	INFCONTEXT	ctx;
	char	value[128];
	DWORD	reqsize;

	if (!SetupFindFirstLine(hinf, section, key, &ctx))
		return FALSE;
	if (!SetupGetStringField(&ctx, 1, value, sizeof(value), &reqsize))
		return FALSE;
	return _stricmp(value, expected) == 0;
}

static BOOL
is_swusb_oem_inf(HINF hinf)
{
	if (!inf_field_iequals(hinf, "Version", "CatalogFile", "SWUSB.cat"))
		return FALSE;
	/* Accept both the new unique provider key and older SWUSB packages. */
	return inf_field_iequals(hinf, "Version", "Provider", "SWUSB") ||
		inf_field_iequals(hinf, "Strings", "SWUSB_Provider", "SWUSB") ||
		inf_field_iequals(hinf, "Strings", "Provider", "SWUSB");
}

static BOOL
is_driver_oem_inf(drv_info_t *pinfo, const char *inf_path)
{
	HINF	hinf;
	BOOL	found = FALSE;
	char	*full_path;

	full_path = get_windows_inf_path(inf_path);
	if (full_path == NULL)
		return FALSE;

	hinf = SetupOpenInfFile(full_path, NULL, INF_STYLE_WIN4, NULL);
	free(full_path);
	if (hinf == INVALID_HANDLE_VALUE) {
		dbg("cannot open inf file: %s", inf_path);
		return FALSE;
	}

	if (inf_has_hwid(hinf, pinfo)) {
		if (is_wdm_swusb_pinfo(pinfo))
			found = is_swusb_oem_inf(hinf);
		else
			found = TRUE;
	}

	SetupCloseInfFile(hinf);
	return found;
}

static BOOL
inf_path_is_swusb_package(const char *inf_path)
{
	drv_info_t	*pinfo = &drv_infos[DRIVER_ROOT];

	if (inf_path == NULL || inf_path[0] == '\0')
		return FALSE;
	return is_driver_oem_inf(pinfo, inf_path);
}

static BOOL
is_swusb_device_id(const char *instance_id)
{
	if (instance_id == NULL)
		return FALSE;
	if (_strnicmp(instance_id, "ROOT\\SWUSB\\", 11) == 0)
		return TRUE;
	if (_strnicmp(instance_id, "SWUSB\\", 6) == 0)
		return TRUE;
	if (_strnicmp(instance_id, "USB\\ROOT_HUB&VID_1209&PID_8250", 29) == 0)
		return TRUE;
	return FALSE;
}

static const char *
inf_basename(const char *inf_path)
{
	const char	*base;

	if (inf_path == NULL)
		return "";
	base = strrchr(inf_path, '\\');
	return base ? base + 1 : inf_path;
}

static BOOL
get_device_inf_path(HDEVINFO hdevinfoset, PSP_DEVINFO_DATA pdevinfo, char *inf_path, DWORD inf_path_size)
{
	HKEY	hkey;
	DWORD	type, size;

	inf_path[0] = '\0';
	hkey = SetupDiOpenDevRegKey(hdevinfoset, pdevinfo, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
	if (hkey == INVALID_HANDLE_VALUE)
		return FALSE;
	size = inf_path_size;
	if (RegQueryValueEx(hkey, "InfPath", NULL, &type, (LPBYTE)inf_path, &size) != ERROR_SUCCESS ||
			type != REG_SZ) {
		RegCloseKey(hkey);
		inf_path[0] = '\0';
		return FALSE;
	}
	RegCloseKey(hkey);
	return TRUE;
}

static BOOL
device_has_hwid(HDEVINFO hdevinfoset, PSP_DEVINFO_DATA pdevinfo, const char *hwid)
{
	char	buf[1024];
	char	*id;

	memset(buf, 0, sizeof(buf));
	if (!SetupDiGetDeviceRegistryProperty(hdevinfoset, pdevinfo, SPDRP_HARDWAREID, NULL,
			(PBYTE)buf, sizeof(buf) - 2, NULL))
		return FALSE;
	for (id = buf; *id; id += strlen(id) + 1) {
		if (_stricmp(id, hwid) == 0)
			return TRUE;
	}
	return FALSE;
}

static BOOL
oem_inf_used_by_any_device(const char *oem_inf_name)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	DWORD	i;

	hdevinfoset = SetupDiGetClassDevs(NULL, NULL, NULL, DIGCF_ALLCLASSES);
	if (hdevinfoset == INVALID_HANDLE_VALUE)
		return TRUE;

	for (i = 0; ; i++) {
		char	inf_path[MAX_PATH];

		memset(&devinfo, 0, sizeof(devinfo));
		devinfo.cbSize = sizeof(devinfo);
		if (!SetupDiEnumDeviceInfo(hdevinfoset, i, &devinfo))
			break;
		if (!get_device_inf_path(hdevinfoset, &devinfo, inf_path, sizeof(inf_path)))
			continue;
		if (_stricmp(inf_basename(inf_path), inf_basename(oem_inf_name)) == 0) {
			SetupDiDestroyDeviceInfoList(hdevinfoset);
			return TRUE;
		}
	}

	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return FALSE;
}

static BOOL
oem_inf_used_by_foreign_device(const char *oem_inf_name)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	DWORD	i;
	BOOL	foreign = FALSE;

	hdevinfoset = SetupDiGetClassDevs(NULL, NULL, NULL, DIGCF_ALLCLASSES);
	if (hdevinfoset == INVALID_HANDLE_VALUE)
		return TRUE;

	for (i = 0; ; i++) {
		char	instance_id[MAX_DEVICE_ID_LEN];
		char	inf_path[MAX_PATH];

		memset(&devinfo, 0, sizeof(devinfo));
		devinfo.cbSize = sizeof(devinfo);
		if (!SetupDiEnumDeviceInfo(hdevinfoset, i, &devinfo))
			break;
		if (!SetupDiGetDeviceInstanceId(hdevinfoset, &devinfo, instance_id, sizeof(instance_id), NULL))
			continue;
		if (!get_device_inf_path(hdevinfoset, &devinfo, inf_path, sizeof(inf_path)))
			continue;
		if (_stricmp(inf_basename(inf_path), inf_basename(oem_inf_name)) == 0 &&
				!is_swusb_device_id(instance_id)) {
			dbg("%s is still used by non-SWUSB device %s", oem_inf_name, instance_id);
			foreign = TRUE;
			break;
		}
	}

	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return foreign;
}

static BOOL
hwid_bound_to_foreign_driver(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	DWORD	i;
	BOOL	foreign = FALSE;

	if (!is_wdm_swusb_pinfo(pinfo))
		return FALSE;

	hdevinfoset = SetupDiGetClassDevs(NULL, NULL, NULL, DIGCF_ALLCLASSES);
	if (hdevinfoset == INVALID_HANDLE_VALUE)
		return TRUE;

	for (i = 0; ; i++) {
		char	instance_id[MAX_DEVICE_ID_LEN];
		char	inf_path[MAX_PATH];

		memset(&devinfo, 0, sizeof(devinfo));
		devinfo.cbSize = sizeof(devinfo);
		if (!SetupDiEnumDeviceInfo(hdevinfoset, i, &devinfo))
			break;
		if (!device_has_hwid(hdevinfoset, &devinfo, pinfo->hwid))
			continue;
		if (!SetupDiGetDeviceInstanceId(hdevinfoset, &devinfo, instance_id, sizeof(instance_id), NULL))
			continue;
		if (is_wdm_swusb_pinfo(pinfo) && is_swusb_device_id(instance_id))
			continue;
		if (!get_device_inf_path(hdevinfoset, &devinfo, inf_path, sizeof(inf_path)))
			continue;
		if (is_wdm_swusb_pinfo(pinfo) && inf_path_is_swusb_package(inf_path))
			continue;
		dbg("%s is bound to non-SWUSB driver %s on %s", pinfo->hwid, inf_path, instance_id);
		foreign = TRUE;
		break;
	}

	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return foreign;
}

static char *
get_oem_inf_pattern(void)
{
	char	oem_inf_pattern[MAX_PATH];
	char	windir[MAX_PATH];

	if (GetWindowsDirectory(windir, MAX_PATH) == 0)
		return NULL;
	snprintf(oem_inf_pattern, MAX_PATH, "%s\\inf\\oem*.inf", windir);
	return _strdup(oem_inf_pattern);
}

static char *
get_oem_inf(drv_info_t *pinfo)
{
	char	*oem_inf_pattern;
	HANDLE	hFind;
	WIN32_FIND_DATA	wfd;
	char	*oem_inf_name = NULL;

	oem_inf_pattern = get_oem_inf_pattern();
	if (oem_inf_pattern == NULL) {
		dbg("failed to get oem inf pattern");
		return NULL;
	}

	hFind = FindFirstFile(oem_inf_pattern, &wfd);
	free(oem_inf_pattern);

	if (hFind == INVALID_HANDLE_VALUE) {
		dbg("failed to get oem inf: 0x%lx", GetLastError());
		return NULL;
	}

	do {
		if (is_driver_oem_inf(pinfo, wfd.cFileName)) {
			oem_inf_name = _strdup(wfd.cFileName);
			break;
		}
	} while (FindNextFile(hFind, &wfd));

	FindClose(hFind);

	return oem_inf_name;
}

static BOOL
is_exist_driver_package(drv_info_t *pinfo)
{
	char* oem_inf_name;

	oem_inf_name = get_oem_inf(pinfo);
	if (oem_inf_name == NULL)
		return FALSE;
	free(oem_inf_name);
	return TRUE;
}

static BOOL
uninstall_driver_package(drv_info_t *pinfo)
{
	char	*oem_inf_pattern;
	HANDLE	hFind;
	WIN32_FIND_DATA	wfd;
	BOOL	found = FALSE;
	BOOL	removed = FALSE;
	BOOL	skipped = FALSE;

	oem_inf_pattern = get_oem_inf_pattern();
	if (oem_inf_pattern == NULL) {
		dbg("failed to get oem inf pattern");
		return FALSE;
	}

	hFind = FindFirstFile(oem_inf_pattern, &wfd);
	free(oem_inf_pattern);
	if (hFind == INVALID_HANDLE_VALUE) {
		dbg("failed to get oem inf: 0x%lx", GetLastError());
		return FALSE;
	}

	do {
		if (!is_driver_oem_inf(pinfo, wfd.cFileName))
			continue;
		found = TRUE;
		if (oem_inf_used_by_foreign_device(wfd.cFileName)) {
			info("leave %s in place because another device still references it", wfd.cFileName);
			skipped = TRUE;
			continue;
		}
		if (!SetupUninstallOEMInf(wfd.cFileName, 0, NULL)) {
			dbg("failed to uninstall a old %s driver package %s: 0x%lx",
				pinfo->name, wfd.cFileName, GetLastError());
			FindClose(hFind);
			return FALSE;
		}
		removed = TRUE;
	} while (FindNextFile(hFind, &wfd));

	FindClose(hFind);

	if (!found)
		return FALSE;
	if (skipped && !removed)
		return TRUE;
	return removed || skipped;
}

static void
remove_unused_swusb_packages(drv_info_t *pinfo)
{
	char	*oem_inf_pattern;
	HANDLE	hFind;
	WIN32_FIND_DATA	wfd;

	if (!is_wdm_swusb_pinfo(pinfo))
		return;

	oem_inf_pattern = get_oem_inf_pattern();
	if (oem_inf_pattern == NULL)
		return;

	hFind = FindFirstFile(oem_inf_pattern, &wfd);
	free(oem_inf_pattern);
	if (hFind == INVALID_HANDLE_VALUE)
		return;

	do {
		if (!is_driver_oem_inf(pinfo, wfd.cFileName))
			continue;
		if (oem_inf_used_by_any_device(wfd.cFileName))
			continue;
		if (!SetupUninstallOEMInf(wfd.cFileName, 0, NULL))
			dbg("failed to remove unused SWUSB package %s: 0x%lx", wfd.cFileName, GetLastError());
		else
			info("removed unused SWUSB driver package %s", wfd.cFileName);
	} while (FindNextFile(hFind, &wfd));

	FindClose(hFind);
}

extern BOOL has_certificate(LPCSTR subject);

static int
install_driver_package(drv_info_t *pinfo)
{
	char	*inf_path;
	int	res = 0;

	if (!has_certificate("USBIP Test")) {
		dbg("USBIP Test certificate not found");
		return ERR_CERTIFICATE;
	}

	inf_path = get_source_inf_path(pinfo);
	if (inf_path == NULL)
		return ERR_GENERAL;

	if (!SetupCopyOEMInf(inf_path, NULL, SPOST_PATH, 0, NULL, 0, NULL, NULL)) {
		DWORD	err = GetLastError();
		switch (err) {
		case ERROR_FILE_NOT_FOUND:
			res = ERR_NOTEXIST;
			dbg("%s or driver binary file not found", pinfo->inf_filename);
			break;
		case ERROR_ACCESS_DENIED:
			res = ERR_ACCESS;
			dbg("failed to install %s driver package: access denied", pinfo->name);
			break;
		default:
			res = ERR_GENERAL;
			dbg("failed to install %s driver package: err:%lx", pinfo->name, err);
			break;
		}
	}
	free(inf_path);
	return res;
}

static BOOL
is_exist_device(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	BOOL	exist = FALSE;

	hdevinfoset = SetupDiCreateDeviceInfoList(NULL, NULL);
	if (hdevinfoset == INVALID_HANDLE_VALUE) {
		return FALSE;
	}

	memset(&devinfo, 0, sizeof(SP_DEVINFO_DATA));
	devinfo.cbSize = sizeof(SP_DEVINFO_DATA);
	if (SetupDiOpenDeviceInfo(hdevinfoset, pinfo->device_id, NULL, 0, &devinfo))
		exist = TRUE;
	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return exist;
}

static void
remove_legacy_swusb_children(void)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	DWORD	i;

	hdevinfoset = SetupDiGetClassDevs(NULL, NULL, NULL, DIGCF_ALLCLASSES);
	if (hdevinfoset == INVALID_HANDLE_VALUE)
		return;

	for (i = 0; ; i++) {
		char	instance_id[MAX_DEVICE_ID_LEN];

		memset(&devinfo, 0, sizeof(devinfo));
		devinfo.cbSize = sizeof(devinfo);
		if (!SetupDiEnumDeviceInfo(hdevinfoset, i, &devinfo))
			break;
		if (!SetupDiGetDeviceInstanceId(hdevinfoset, &devinfo, instance_id, sizeof(instance_id), NULL))
			continue;
		if (_strnicmp(instance_id, "SWUSB\\", 6) != 0 &&
		    _strnicmp(instance_id, "USB\\ROOT_HUB&VID_1209&PID_8250", 29) != 0)
			continue;
		dbg("removing leftover SWUSB child %s", instance_id);
		if (!DiUninstallDevice(NULL, hdevinfoset, &devinfo, 0, NULL))
			dbg("cannot remove leftover %s: 0x%lx", instance_id, GetLastError());
	}

	SetupDiDestroyDeviceInfoList(hdevinfoset);
}

static BOOL
uninstall_device(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;

	hdevinfoset = SetupDiCreateDeviceInfoList(NULL, NULL);
	if (hdevinfoset == INVALID_HANDLE_VALUE) {
		dbg("failed to create devinfoset");
		return FALSE;
	}

	memset(&devinfo, 0, sizeof(SP_DEVINFO_DATA));
	devinfo.cbSize = sizeof(SP_DEVINFO_DATA);
	if (!SetupDiOpenDeviceInfo(hdevinfoset, pinfo->device_id, NULL, 0, &devinfo)) {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return FALSE;
	}

	if (!DiUninstallDevice(NULL, hdevinfoset, &devinfo, 0, NULL)) {
		dbg("cannot uninstall device: error: 0x%lx", GetLastError());
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return FALSE;
	}
	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return TRUE;
}

static int
create_devinfo(drv_info_t *pinfo, LPGUID pguid_system, HDEVINFO hdevinfoset, PSP_DEVINFO_DATA pdevinfo)
{
	DWORD	err;

	memset(pdevinfo, 0, sizeof(SP_DEVINFO_DATA));
	pdevinfo->cbSize = sizeof(SP_DEVINFO_DATA);
	if (SetupDiCreateDeviceInfo(hdevinfoset, pinfo->device_id, pguid_system, NULL, NULL, 0, pdevinfo))
		return 0;

	err = GetLastError();
	install_last_error = err;
	switch (err) {
	case ERROR_ACCESS_DENIED:
		dbg("failed to create device info: access denied");
		return ERR_ACCESS;
	default:
		dbg("failed to create a device info: 0x%lx", err);
		return ERR_GENERAL;
	}
}

static BOOL
setup_guid(LPCTSTR classname, LPGUID pguid)
{
	DWORD	reqsize;

	if (!SetupDiClassGuidsFromName(classname, pguid, 1, &reqsize)) {
		dbg("failed to get System setup class");
		return FALSE;
	}
	return TRUE;
}

static BOOL
device_has_expected_class(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	GUID	guid_class;

	if (!setup_guid(pinfo->devclass, &guid_class))
		return FALSE;

	hdevinfoset = SetupDiCreateDeviceInfoList(NULL, NULL);
	if (hdevinfoset == INVALID_HANDLE_VALUE)
		return FALSE;

	memset(&devinfo, 0, sizeof(devinfo));
	devinfo.cbSize = sizeof(devinfo);
	if (!SetupDiOpenDeviceInfo(hdevinfoset, pinfo->device_id, NULL, 0, &devinfo)) {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return FALSE;
	}
	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return IsEqualGUID(&devinfo.ClassGuid, &guid_class);
}

static int
bind_driver_package(drv_info_t *pinfo)
{
	char	*inf_path;
	char	hwid[64];
	BOOL	reboot_required = FALSE;
	size_t	hwid_len;

	inf_path = get_source_inf_path(pinfo);
	if (inf_path == NULL) {
		install_last_error = ERROR_FILE_NOT_FOUND;
		return ERR_GENERAL;
	}

	/* pinfo->hwid is a MULTI_SZ; UpdateDriver wants a single ID. */
	hwid_len = strlen(pinfo->hwid);
	if (hwid_len >= sizeof(hwid)) {
		free(inf_path);
		install_last_error = ERROR_INVALID_PARAMETER;
		return ERR_GENERAL;
	}
	memcpy(hwid, pinfo->hwid, hwid_len + 1);

	if (hwid_bound_to_foreign_driver(pinfo)) {
		free(inf_path);
		install_last_error = ERROR_NOT_SUPPORTED;
		dbg("refuse to bind %s because a non-SWUSB device already uses this hardware id", pinfo->name);
		return ERR_GENERAL;
	}

	if (!UpdateDriverForPlugAndPlayDevices(NULL, hwid, inf_path,
			INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE, &reboot_required)) {
		install_last_error = GetLastError();
		dbg("failed to bind %s driver: 0x%lx", pinfo->name, install_last_error);
		free(inf_path);
		if (install_last_error == ERROR_ACCESS_DENIED)
			return ERR_ACCESS;
		return ERR_GENERAL;
	}
	free(inf_path);
	return 0;
}

static BOOL
remove_existing_device(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;

	hdevinfoset = SetupDiCreateDeviceInfoList(NULL, NULL);
	if (hdevinfoset == INVALID_HANDLE_VALUE) {
		install_last_error = GetLastError();
		return FALSE;
	}

	memset(&devinfo, 0, sizeof(SP_DEVINFO_DATA));
	devinfo.cbSize = sizeof(SP_DEVINFO_DATA);
	if (!SetupDiOpenDeviceInfo(hdevinfoset, pinfo->device_id, NULL, 0, &devinfo)) {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return TRUE;
	}

	if (!DiUninstallDevice(NULL, hdevinfoset, &devinfo, 0, NULL)) {
		install_last_error = GetLastError();
		dbg("cannot remove existing %s device: 0x%lx", pinfo->name, install_last_error);
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return FALSE;
	}
	SetupDiDestroyDeviceInfoList(hdevinfoset);
	return TRUE;
}

static int
install_device(drv_info_t *pinfo)
{
	HDEVINFO	hdevinfoset;
	SP_DEVINFO_DATA	devinfo;
	GUID	guid_class;
	int	ret;

	install_last_error = 0;

	if (!setup_guid(pinfo->devclass, &guid_class)) {
		install_last_error = GetLastError();
		return ERR_GENERAL;
	}

	/* The leftover ROOT\SWUSB node may still be USB class from the previous INF. */
	hdevinfoset = SetupDiCreateDeviceInfoList(NULL, NULL);
	if (hdevinfoset == INVALID_HANDLE_VALUE) {
		install_last_error = GetLastError();
		return ERR_GENERAL;
	}
	memset(&devinfo, 0, sizeof(SP_DEVINFO_DATA));
	devinfo.cbSize = sizeof(SP_DEVINFO_DATA);
	if (SetupDiOpenDeviceInfo(hdevinfoset, pinfo->device_id, NULL, 0, &devinfo)) {
		if (!IsEqualGUID(&devinfo.ClassGuid, &guid_class)) {
			SetupDiDestroyDeviceInfoList(hdevinfoset);
			if (!remove_existing_device(pinfo))
				return ERR_GENERAL;
		}
		else {
			SetupDiDestroyDeviceInfoList(hdevinfoset);
			ret = bind_driver_package(pinfo);
			if (ret)
				return ret;
			if (!device_has_expected_class(pinfo)) {
				install_last_error = ERROR_INVALID_PARAMETER;
				dbg("%s device class does not match %s", pinfo->name, pinfo->devclass);
				return ERR_GENERAL;
			}
			return 0;
		}
	}
	else {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
	}

	hdevinfoset = SetupDiGetClassDevs(&guid_class, NULL, NULL, 0);
	if (hdevinfoset == INVALID_HANDLE_VALUE) {
		install_last_error = GetLastError();
		dbg("failed to create devinfoset: 0x%lx", install_last_error);
		return ERR_GENERAL;
	}

	ret = create_devinfo(pinfo, &guid_class, hdevinfoset, &devinfo);
	if (ret) {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return ret;
	}

	if (!SetupDiSetDeviceRegistryProperty(hdevinfoset, &devinfo, SPDRP_HARDWAREID, pinfo->hwid, (DWORD)(strlen(pinfo->hwid) + 2))) {
		install_last_error = GetLastError();
		dbg("failed to set hw id: 0x%lx", install_last_error);
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return ERR_GENERAL;
	}
	if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, hdevinfoset, &devinfo)) {
		install_last_error = GetLastError();
		dbg("failed to register: 0x%lx", install_last_error);
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		return ERR_GENERAL;
	}
	if (!DiInstallDevice(NULL, hdevinfoset, &devinfo, NULL, 0, NULL)) {
		install_last_error = GetLastError();
		dbg("failed to install: 0x%lx", install_last_error);
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		ret = bind_driver_package(pinfo);
	}
	else {
		SetupDiDestroyDeviceInfoList(hdevinfoset);
		/* DiInstallDevice may pick an older USB-class SWUSB package with the same HWID. */
		ret = bind_driver_package(pinfo);
	}
	if (ret)
		return ret;
	if (!device_has_expected_class(pinfo)) {
		install_last_error = ERROR_INVALID_PARAMETER;
		dbg("%s device class does not match %s", pinfo->name, pinfo->devclass);
		return ERR_GENERAL;
	}
	return 0;
}

static int
install_vhci(int type)
{
	drv_info_t	*pinfo = &drv_infos[type];
	int	ret;

	if (is_exist_driver_package(pinfo)) {
		if (force)
			uninstall_driver_package(pinfo);
	}
	ret = install_driver_package(pinfo);
	if (ret < 0) {
		switch (ret) {
		case ERR_ACCESS:
			err("access denied: make sure you are running as administrator");
			break;
		case ERR_CERTIFICATE:
			err("\"USBIP Test\" certificate not found. Please install first!");
			break;
		default:
			err("cannot install %s driver package", pinfo->name);
		}
		return 2;
	}

	ret = install_device(pinfo);
	if (ret < 0) {
		switch (ret) {
		case ERR_ACCESS:
			err("access denied: make sure you are running as administrator");
			break;
		default:
			err("cannot install %s device (0x%lx)", pinfo->name, install_last_error);
			break;
		}
		return 4;
	}

	remove_unused_swusb_packages(pinfo);
	return 0;
}

static BOOL
check_files(const char *fnames[], BOOL verbose)
{
	int	i;

	for (i = 0; fnames[i]; i++) {
		if (!is_exist_fname(fnames[i])) {
			if (verbose)
				err("%s: file not found", fnames[i]);
			return FALSE;
		}
	}
	return TRUE;
}

static BOOL
check_files_wdm(BOOL verbose)
{
	const char	*fnames[] = { "SWUSB.sys", "SWUSB.inf", "SWUSB.cat", NULL };

	return check_files(fnames, verbose);
}

static BOOL
check_files_ude(BOOL verbose)
{
	const char	*fnames[] = { "usbip_vhci_ude.sys", "usbip_vhci_ude.inf", "usbip_vhci_ude.cat", NULL };

	return check_files(fnames, verbose);
}

static int
install_vhci_wdm(void)
{
	int	ret;

	if (!check_files_wdm(TRUE)) {
		err("cannot install vhci(wdm) driver");
		return 2;
	}
	ret = install_vhci(DRIVER_ROOT);
	if (ret != 0)
		return ret;

	remove_legacy_swusb_children();
	info("vhci(wdm) driver installed successfully");
	return 0;
}

static int
install_vhci_ude(void)
{
	int	ret;

	if (!check_files_ude(TRUE)) {
		err("cannot install vhci(ude) driver");
		return 2;
	}
	ret = install_vhci(DRIVER_VHCI_UDE);
	if (ret == 0) {
		info("vhci(ude) driver installed successfully");
	}
	return ret;
}

static int
install_vhci_both(void)
{
	if (!check_files_ude(FALSE)) {
		if (!check_files_wdm(TRUE))
			err("cannot install vhci driver packages");
		return install_vhci_wdm();
	}
	return install_vhci_ude();
}

static int
uninstall_vhci(int type)
{
	drv_info_t	*pinfo = &drv_infos[type];

	if (!is_exist_device(pinfo)) {
		if (!is_exist_driver_package(pinfo)) {
			if (force)
				return 0;
			err("no %s driver found", pinfo->name);
			return 3;
		}
	}
	else {
		if (!uninstall_device(pinfo)) {
			return 2;
		}
	}

	if (!uninstall_driver_package(pinfo)) {
		err("cannot uninstall %s driver package", pinfo->name);
		return 4;
	}
	return 0;
}

static int
uninstall_vhci_wdm(void)
{
	int	ret;

	ret = uninstall_vhci(DRIVER_ROOT);
	if (ret != 0)
		return ret;

	remove_legacy_swusb_children();
	info("vhci(wdm) drivers uninstalled");
	return 0;
}

static int
uninstall_vhci_ude(void)
{
	int	ret;

	ret = uninstall_vhci(DRIVER_VHCI_UDE);
	if (ret == 0) {
		info("vhci(ude) driver uninstalled");
	}
	return ret;
}

static int
uninstall_vhci_both(void)
{
	int	ret;

	if (!is_exist_driver_package(&drv_infos[DRIVER_VHCI_UDE])) {
		if (!is_exist_driver_package(&drv_infos[DRIVER_VHCI_WDM])) {
			if (force)
				return 0;
			err("no vhci driver found");
			return 5;
		}
		return uninstall_vhci_wdm();
	}
	if (!is_exist_driver_package(&drv_infos[DRIVER_VHCI_WDM])) {
		return uninstall_vhci_ude();
	}
	ret = uninstall_vhci_wdm();
	if (ret != 0)
		return ret;
	return uninstall_vhci_ude();
}

static int
parse_opts(int argc, char *argv[])
{
	static const struct option opts[] = {
		{ "wdm", required_argument, NULL, 'w' },
		{ "ude", required_argument, NULL, 'u' },
		{ "force", required_argument, NULL, 'f' },
		{ NULL, 0, NULL, 0 }
	};

	for (;;) {
		int	opt = getopt_long(argc, argv, "wuf", opts, NULL);

		if (opt == -1)
			break;

		switch (opt) {
		case 'w':
			only_wdm = TRUE;
			break;
		case 'u':
			only_ude = TRUE;
			break;
		case 'f':
			force = TRUE;
			break;
		default:
			return FALSE;
		}
	}
	if (only_wdm && only_ude)
		only_wdm = only_ude = FALSE;
	return TRUE;
}

int
usbip_install(int argc, char *argv[])
{
	if (!parse_opts(argc, argv)) {
		usbip_install_usage();
		return 1;
	}
	if (only_wdm)
		return install_vhci_wdm();
	if (only_ude)
		return install_vhci_ude();
	return install_vhci_both();
}

int
usbip_uninstall(int argc, char *argv[])
{
	if (!parse_opts(argc, argv)) {
		usbip_uninstall_usage();
		return 1;
	}
	if (only_wdm)
		return uninstall_vhci_wdm();
	if (only_ude)
		return uninstall_vhci_ude();
	return uninstall_vhci_both();
}