#include "vhci.h"

#include "vhci_pnp.h"

#define MAX_HUB_PORTS		6

static PAGEABLE BOOLEAN
is_valid_vdev_hwid(PDEVICE_OBJECT devobj)
{
	LPWSTR	hwid;
	UNICODE_STRING	ustr_hwid_devprop, ustr_hwid;
	BOOLEAN	res;

	hwid = get_device_prop(devobj, DevicePropertyHardwareID, NULL);
	if (hwid == NULL)
		return FALSE;

	RtlInitUnicodeString(&ustr_hwid_devprop, hwid);
	RtlInitUnicodeString(&ustr_hwid, HWID_ROOT);
	res = RtlEqualUnicodeString(&ustr_hwid, &ustr_hwid_devprop, TRUE);
	ExFreePoolWithTag(hwid, USBIP_VHCI_POOL_TAG);
	return res;
}

static PAGEABLE pvdev_t
create_internal_fdo(pvdev_t parent, vdev_type_t type, PDEVICE_OBJECT pdo)
{
	pvdev_t	vdev;
	PDEVICE_OBJECT	devobj;

	PAGED_CODE();

	DBGI(DBG_VHUB, "creating internal %s\n", dbg_vdev_type(type));

	if ((devobj = vdev_create(parent->Self->DriverObject, type)) == NULL)
		return NULL;

	vdev = DEVOBJ_TO_VDEV(devobj);
	vdev->parent = parent;
	vdev->pdo = pdo;
	devobj->Flags &= ~DO_DEVICE_INITIALIZING;
	return vdev;
}

static PAGEABLE void
init_dev_vhci(pvdev_t vdev)
{
	pvhci_dev_t	vhci = (pvhci_dev_t)vdev;

	RtlUnicodeStringInitEx(&vhci->DevIntfVhci, NULL, STRSAFE_IGNORE_NULLS);
	RtlUnicodeStringInitEx(&vhci->DevIntfUSBHC, NULL, STRSAFE_IGNORE_NULLS);
}

static PAGEABLE void
init_dev_vhub(pvdev_t vdev)
{
	pvhub_dev_t	vhub = (pvhub_dev_t)vdev;

	ExInitializeFastMutex(&vhub->Mutex);
	InitializeListHead(&vhub->head_vpdo);

	vhub->OutstandingIO = 1;

	// Initialize the remove event to Not-Signaled.  This event
	// will be set when the OutstandingIO will become 0.
	KeInitializeEvent(&vhub->RemoveEvent, SynchronizationEvent, FALSE);

	vhub->n_max_ports = MAX_HUB_PORTS;
	RtlUnicodeStringInitEx(&vhub->DevIntfRootHub, NULL, STRSAFE_IGNORE_NULLS);
}

static PAGEABLE NTSTATUS
init_dev_root(pvdev_t vdev)
{
	pvdev_t	vhci, vhub;

	vhci = create_internal_fdo(vdev, VDEV_VHCI, vdev->pdo);
	if (vhci == NULL)
		return STATUS_INSUFFICIENT_RESOURCES;
	init_dev_vhci(vhci);

	vhub = create_internal_fdo(vhci, VDEV_VHUB, vdev->pdo);
	if (vhub == NULL) {
		IoDeleteDevice(vhci->Self);
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	init_dev_vhub(vhub);
	vhci->child_pdo = vhub;
	return STATUS_SUCCESS;
}

static PAGEABLE NTSTATUS
add_root_vdev(__in PDRIVER_OBJECT drvobj, __in PDEVICE_OBJECT pdo)
{
	PDEVICE_OBJECT	devobj;
	pvdev_t		vdev;
	NTSTATUS	status;

	PAGED_CODE();

	DBGI(DBG_GENERAL | DBG_PNP, "adding root: pdo: 0x%p\n", pdo);

	devobj = vdev_create(drvobj, VDEV_ROOT);
	if (devobj == NULL)
		return STATUS_UNSUCCESSFUL;

	vdev = DEVOBJ_TO_VDEV(devobj);
	vdev->pdo = pdo;

	// Attach our vhub to the device stack.
	// The return value of IoAttachDeviceToDeviceStack is the top of the
	// attachment chain.  This is where all the IRPs should be routed.
	vdev->devobj_lower = IoAttachDeviceToDeviceStack(devobj, pdo);
	if (vdev->devobj_lower == NULL) {
		DBGE(DBG_PNP, "failed to attach device stack\n");
		IoDeleteDevice(devobj);
		return STATUS_NO_SUCH_DEVICE;
	}

	status = init_dev_root(vdev);
	if (!NT_SUCCESS(status)) {
		IoDetachDevice(vdev->devobj_lower);
		IoDeleteDevice(devobj);
		return status;
	}

	DBGI(DBG_PNP, "root added: vdev: %p\n", vdev);

	// We are done with initializing, so let's indicate that and return.
	// This should be the final step in the AddDevice process.
	devobj->Flags &= ~DO_DEVICE_INITIALIZING;

	return STATUS_SUCCESS;
}

PAGEABLE NTSTATUS
vhci_add_device(__in PDRIVER_OBJECT drvobj, __in PDEVICE_OBJECT pdo)
{
	PAGED_CODE();

	if (!is_valid_vdev_hwid(pdo)) {
		DBGE(DBG_GENERAL | DBG_PNP, "invalid hw id\n");
		return STATUS_INVALID_PARAMETER;
	}
	if (vhci_find_vdev(drvobj, VDEV_ROOT) != NULL) {
		DBGE(DBG_GENERAL | DBG_PNP, "root device already exists\n");
		return STATUS_DEVICE_ALREADY_ATTACHED;
	}
	return add_root_vdev(drvobj, pdo);
}
