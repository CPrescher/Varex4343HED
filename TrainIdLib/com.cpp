#include "com.h"
#include <cstring>

HANDLE open_port(LPCWSTR PortSpecifier) {
	std::wstring path(PortSpecifier ? PortSpecifier : L"COM3");
	if (path.rfind(L"\\\\.\\", 0) != 0) {
		path = L"\\\\.\\" + path;
	}
	return CreateFileW(
		path.c_str(),
		GENERIC_READ,
		0,
		NULL,
		OPEN_EXISTING,
		0,
		NULL
	);
}

void close_port(HANDLE hPort) {
	if (hPort != INVALID_HANDLE_VALUE && hPort != NULL) {
		CloseHandle(hPort);
	}
}

bool set_dcb(HANDLE hPort, DCB* out_dcb) {
	if (hPort == INVALID_HANDLE_VALUE || hPort == NULL) {
		return false;
	}

	DCB dcb;
	std::memset(&dcb, 0, sizeof(dcb));
	dcb.DCBlength = sizeof(DCB);
	if (!GetCommState(hPort, &dcb)) {
		return false;
	}

	dcb.BaudRate = CBR_115200; // 115200 Baud
	dcb.ByteSize = 8;          // 8 data bits
	dcb.Parity = NOPARITY;     // no parity
	dcb.StopBits = ONESTOPBIT; // 1 stop bit
	dcb.fBinary = TRUE;
	dcb.fParity = FALSE;
	dcb.fOutxCtsFlow = FALSE;
	dcb.fOutxDsrFlow = FALSE;
	dcb.fDsrSensitivity = FALSE;
	dcb.fOutX = FALSE;
	dcb.fInX = FALSE;
	dcb.fAbortOnError = FALSE;

	if (!SetCommState(hPort, &dcb)) {
		return false;
	}

	COMMTIMEOUTS timeouts;
	std::memset(&timeouts, 0, sizeof(timeouts));
	timeouts.ReadIntervalTimeout = 50;
	timeouts.ReadTotalTimeoutMultiplier = 0;
	timeouts.ReadTotalTimeoutConstant = 500;
	if (!SetCommTimeouts(hPort, &timeouts)) {
		return false;
	}

	PurgeComm(hPort, PURGE_RXCLEAR);

	if (out_dcb != nullptr) {
		*out_dcb = dcb;
	}
	return true;
}

SerialStatus read_byte(HANDLE hPort, char& out_byte) {
	out_byte = 0;
	DWORD dwBytesTransferred = 0;
	if (!ReadFile(hPort, &out_byte, 1, &dwBytesTransferred, NULL)) {
		return SerialStatus::Error;
	}
	if (dwBytesTransferred == 0) {
		return SerialStatus::Timeout;
	}
	return SerialStatus::Ok;
}

SerialStatus align_to_start(HANDLE hPort, size_t max_skip) {
	char b = 0;
	for (size_t skipped = 0; skipped < max_skip; ++skipped) {
		SerialStatus st = read_byte(hPort, b);
		if (st != SerialStatus::Ok) {
			return st;
		}
		if (b == stx) {
			return SerialStatus::Ok;
		}
	}
	return SerialStatus::Timeout;
}

SerialStatus read_until_etx(HANDLE hPort, std::string& payload, size_t max_len) {
	payload.clear();
	payload.reserve(32);

	const size_t max_total_reads = max_len * 2;
	char b = 0;
	for (size_t total = 0; total < max_total_reads; ++total) {
		SerialStatus st = read_byte(hPort, b);
		if (st != SerialStatus::Ok) {
			payload.clear();
			return st;
		}
		if (b == etx) {
			return SerialStatus::Ok;
		}
		if (b == stx) {
			// Saw a fresh start-of-frame before ETX; restart capture from here
			payload.clear();
			continue;
		}
		if (payload.size() < max_len) {
			payload.push_back(b);
		}
		else {
			payload.clear();
			return SerialStatus::Timeout; // exceeded max_len; discard and resync
		}
	}
	payload.clear();
	return SerialStatus::Timeout;
}
