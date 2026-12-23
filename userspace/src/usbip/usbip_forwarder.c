#include "usbip_windows.h"

#include "usbip_forward.h"
#include "usbip_vhci_api.h"
#include "usbip.h"

static HANDLE
read_handle_value(HANDLE hStdin)
{
	HANDLE	handle;
	LPBYTE	buf = (LPBYTE)&handle;
	DWORD	buflen = sizeof(HANDLE);

	while (buflen > 0) {
		DWORD	nread;

		if (!ReadFile(hStdin, buf + sizeof(HANDLE) - buflen, buflen, &nread, NULL)) {
			return INVALID_HANDLE_VALUE;
		}
		if (nread == 0)
			return INVALID_HANDLE_VALUE;
		buflen -= nread;
	}
	return handle;
}

static void
shutdown_device(HANDLE hdev)
{
	unsigned long	unused;

	DeviceIoControl(hdev, IOCTL_USBIP_VHCI_SHUTDOWN_HARDWARE, NULL, 0, NULL, 0, &unused, NULL);
}

int
usbip_run_forwarder(void)
{
	HANDLE	hdev, sockfd;
	HANDLE	hStdin, hStdout;

	hStdin = GetStdHandle(STD_INPUT_HANDLE);
	hStdout = GetStdHandle(STD_OUTPUT_HANDLE);

	hdev = read_handle_value(hStdin);
	sockfd = read_handle_value(hStdin);
	if (hdev == INVALID_HANDLE_VALUE || sockfd == INVALID_HANDLE_VALUE)
		return 1;

	usbip_forward(hdev, sockfd, FALSE);
	shutdown_device(hdev);

	CloseHandle(sockfd);
	CloseHandle(hdev);
	CloseHandle(hStdin);
	CloseHandle(hStdout);
	return 0;
}
