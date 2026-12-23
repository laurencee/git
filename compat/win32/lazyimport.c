/*
 * Loads some system DLLs when a function in them is first called.
 *
 * Every DLL that a program imports makes each start of it slower, and most
 * Git commands never call the functions listed here. The linker takes a
 * function from an import library only if nothing else defines it, so this
 * file defines them, both by name and as the "__imp_" pointer that calls to
 * a DLL go through. That also covers calls made by the libraries that are
 * linked into Git.
 *
 * A function that is missing below still works, but its DLL is then loaded
 * at every start again. t0061 checks for that.
 */
#include "git-compat-util.h"

#if defined(__MINGW64__) && defined(__x86_64__)

typedef void (*function_address)(void);

struct lazy_import {
	/* Must come first: callers use this struct as a function pointer. */
	function_address address;
	const char *dll;
	const char *fallback_dll;
	const char *name;
};

/*
 * Finds the function and lets later calls go to it directly. Threads can do
 * this at the same time, as they all store the same address.
 */
__attribute__((used))
static function_address resolve_lazy_import(struct lazy_import *import)
			__asm__("resolve_lazy_import");
static function_address resolve_lazy_import(struct lazy_import *import)
{
	DWORD last_error = GetLastError();
	const char *dlls[] = { import->dll, import->fallback_dll };
	function_address address = NULL;

	for (size_t i = 0; !address && i < ARRAY_SIZE(dlls) && dlls[i]; i++) {
		HMODULE dll = LoadLibraryExA(dlls[i], NULL,
					     LOAD_LIBRARY_SEARCH_SYSTEM32);

		if (dll)
			address = (function_address)GetProcAddress(
							dll, import->name);
	}
	if (!address)
		die("could not find %s() in %s", import->name, import->dll);

	__atomic_store_n(&import->address, address, __ATOMIC_RELAXED);
	SetLastError(last_error);
	return address;
}

/*
 * Runs in place of a function that has not been resolved yet, with its
 * "struct lazy_import" in %rax. It keeps the arguments, which are in these
 * registers and on the stack, for the function itself. None of the functions
 * has floating-point arguments.
 */
__asm__(
"	.text\n"
"	.seh_proc call_lazy_import\n"
"call_lazy_import:\n"
"	subq	$72, %rsp\n"
"	.seh_stackalloc 72\n"
"	.seh_endprologue\n"
"	movq	%rcx, 32(%rsp)\n"
"	movq	%rdx, 40(%rsp)\n"
"	movq	%r8, 48(%rsp)\n"
"	movq	%r9, 56(%rsp)\n"
"	movq	%rax, %rcx\n"
"	call	resolve_lazy_import\n"
"	movq	32(%rsp), %rcx\n"
"	movq	40(%rsp), %rdx\n"
"	movq	48(%rsp), %r8\n"
"	movq	56(%rsp), %r9\n"
"	addq	$72, %rsp\n"
"	jmp	*%rax\n"
"	.seh_endproc\n"
);

#define LAZY_IMPORT_FROM(dll, fallback_dll, name) \
	void lazy_##name(void) __asm__("lazy_" #name); \
	extern struct lazy_import import_##name __asm__("__imp_" #name); \
	struct lazy_import import_##name = { \
		lazy_##name, dll, fallback_dll, #name \
	}; \
	__asm__( \
	"	.text\n" \
	"	.globl	" #name "\n" \
	#name ":\n" \
	"	jmp	*__imp_" #name "(%rip)\n" \
	"lazy_" #name ":\n" \
	"	leaq	__imp_" #name "(%rip), %rax\n" \
	"	jmp	call_lazy_import\n" \
	)

/*
 * advapi32.dll loads several other DLLs and gets these functions from smaller
 * ones. Take them from there, and from advapi32.dll if a version of Windows
 * has them elsewhere.
 */
#define ADVAPI32_IMPORT(dll, name) LAZY_IMPORT_FROM(dll, "advapi32.dll", name)
/* Define the functions of Windows, not our wrappers for them. */
#undef accept
#undef bind
#undef connect
#undef getaddrinfo
#undef gethostbyname
#undef gethostname
#undef listen
#undef setsockopt
#undef shutdown
#undef socket

#define WS2_32_IMPORT(name) LAZY_IMPORT_FROM("ws2_32.dll", NULL, name)

ADVAPI32_IMPORT("kernelbase.dll", AllocateAndInitializeSid);
ADVAPI32_IMPORT("kernelbase.dll", CheckTokenMembership);
ADVAPI32_IMPORT("kernelbase.dll", CopySid);
ADVAPI32_IMPORT("kernelbase.dll", EqualSid);
ADVAPI32_IMPORT("kernelbase.dll", FreeSid);
ADVAPI32_IMPORT("kernelbase.dll", GetLengthSid);
ADVAPI32_IMPORT("kernelbase.dll", GetTokenInformation);
ADVAPI32_IMPORT("kernelbase.dll", InitializeSecurityDescriptor);
ADVAPI32_IMPORT("kernelbase.dll", IsValidSid);
ADVAPI32_IMPORT("kernelbase.dll", IsWellKnownSid);
ADVAPI32_IMPORT("kernelbase.dll", OpenProcessToken);
ADVAPI32_IMPORT("kernelbase.dll", RegCloseKey);
ADVAPI32_IMPORT("kernelbase.dll", RegOpenKeyExA);
ADVAPI32_IMPORT("kernelbase.dll", RegQueryValueExA);
ADVAPI32_IMPORT("kernelbase.dll", SetSecurityDescriptorDacl);
ADVAPI32_IMPORT("ntmarta.dll", GetNamedSecurityInfoW);
ADVAPI32_IMPORT("cryptbase.dll", SystemFunction036);
ADVAPI32_IMPORT("sechost.dll", CloseServiceHandle);
ADVAPI32_IMPORT("sechost.dll", CredDeleteW);
ADVAPI32_IMPORT("sechost.dll", CredEnumerateW);
ADVAPI32_IMPORT("sechost.dll", CredFree);
ADVAPI32_IMPORT("sechost.dll", CredReadW);
ADVAPI32_IMPORT("sechost.dll", CredWriteW);
ADVAPI32_IMPORT("sechost.dll", OpenSCManagerA);
ADVAPI32_IMPORT("sechost.dll", OpenServiceA);
ADVAPI32_IMPORT("sechost.dll", QueryServiceStatusEx);
LAZY_IMPORT_FROM("advapi32.dll", NULL, ConvertSidToStringSidA);
LAZY_IMPORT_FROM("advapi32.dll", NULL, GetUserNameW);
LAZY_IMPORT_FROM("advapi32.dll", NULL, LookupAccountSidA);
LAZY_IMPORT_FROM("advapi32.dll", NULL, SetEntriesInAclA);

WS2_32_IMPORT(GetHostNameW);
WS2_32_IMPORT(WSACleanup);
WS2_32_IMPORT(WSADuplicateSocketW);
WS2_32_IMPORT(WSAEnumNetworkEvents);
WS2_32_IMPORT(WSAEventSelect);
WS2_32_IMPORT(WSAGetLastError);
WS2_32_IMPORT(WSARecv);
WS2_32_IMPORT(WSASend);
WS2_32_IMPORT(WSASetLastError);
WS2_32_IMPORT(WSASocketA);
WS2_32_IMPORT(WSASocketW);
WS2_32_IMPORT(WSAStartup);
WS2_32_IMPORT(__WSAFDIsSet);
WS2_32_IMPORT(accept);
WS2_32_IMPORT(bind);
WS2_32_IMPORT(closesocket);
WS2_32_IMPORT(connect);
WS2_32_IMPORT(freeaddrinfo);
WS2_32_IMPORT(getaddrinfo);
WS2_32_IMPORT(gethostbyname);
WS2_32_IMPORT(gethostname);
WS2_32_IMPORT(getnameinfo);
WS2_32_IMPORT(getpeername);
WS2_32_IMPORT(getsockname);
WS2_32_IMPORT(getsockopt);
WS2_32_IMPORT(htons);
WS2_32_IMPORT(ioctlsocket);
WS2_32_IMPORT(listen);
WS2_32_IMPORT(ntohs);
WS2_32_IMPORT(recv);
WS2_32_IMPORT(recvfrom);
WS2_32_IMPORT(select);
WS2_32_IMPORT(send);
WS2_32_IMPORT(sendto);
WS2_32_IMPORT(setsockopt);
WS2_32_IMPORT(shutdown);

/* Used by the Rust standard library. */
LAZY_IMPORT_FROM("userenv.dll", NULL, GetUserProfileDirectoryW);
LAZY_IMPORT_FROM("bcryptprimitives.dll", NULL, ProcessPrng);

/* Used by libcurl and OpenSSL when they are linked statically. */
LAZY_IMPORT_FROM("advapi32.dll", NULL, DeregisterEventSource);
LAZY_IMPORT_FROM("advapi32.dll", NULL, RegisterEventSourceW);
LAZY_IMPORT_FROM("advapi32.dll", NULL, ReportEventW);
WS2_32_IMPORT(WSACloseEvent);
WS2_32_IMPORT(WSACreateEvent);
WS2_32_IMPORT(WSAIoctl);
WS2_32_IMPORT(WSAResetEvent);
WS2_32_IMPORT(WSASetEvent);
WS2_32_IMPORT(WSAWaitForMultipleEvents);
WS2_32_IMPORT(gethostbyaddr);
WS2_32_IMPORT(getservbyname);
WS2_32_IMPORT(getservbyport);
WS2_32_IMPORT(htonl);
WS2_32_IMPORT(inet_addr);
WS2_32_IMPORT(inet_ntoa);
WS2_32_IMPORT(socket);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertAddCertificateContextToStore);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertCloseStore);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertCreateCertificateChainEngine);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertEnumCertificatesInStore);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertFindCertificateInStore);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertFindExtension);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertFreeCertificateChain);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertFreeCertificateChainEngine);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertFreeCertificateContext);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertGetCertificateChain);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertGetEnhancedKeyUsage);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertGetIntendedKeyUsage);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertGetNameStringA);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertGetNameStringW);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertOpenStore);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CertOpenSystemStoreW);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CryptDecodeObjectEx);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CryptQueryObject);
LAZY_IMPORT_FROM("crypt32.dll", NULL, CryptStringToBinaryW);
LAZY_IMPORT_FROM("crypt32.dll", NULL, PFXImportCertStore);
LAZY_IMPORT_FROM("user32.dll", NULL, GetProcessWindowStation);
LAZY_IMPORT_FROM("user32.dll", NULL, GetUserObjectInformationW);
LAZY_IMPORT_FROM("user32.dll", NULL, MessageBoxW);
LAZY_IMPORT_FROM("bcrypt.dll", NULL, BCryptGenRandom);
LAZY_IMPORT_FROM("iphlpapi.dll", NULL, if_nametoindex);
LAZY_IMPORT_FROM("secur32.dll", NULL, InitSecurityInterfaceW);

/*
 * The stack protector's secret value. The C runtime would set it before main()
 * starts with rand_s(), which loads advapi32.dll. Use what Microsoft's runtime
 * uses for this instead, and add the random number that Windows gives every
 * process to encode pointers with.
 */
void *__stack_chk_guard;

__attribute__((constructor, optimize("no-stack-protector")))
static void init_stack_guard(void)
{
	LARGE_INTEGER counter;
	FILETIME now;
	uint64_t guard;

	QueryPerformanceCounter(&counter);
	GetSystemTimeAsFileTime(&now);
	guard = (uint64_t)(uintptr_t)EncodePointer(&now) ^ counter.QuadPart ^
		((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) ^
		((uint64_t)GetCurrentThreadId() << 32 | GetCurrentProcessId());
	__stack_chk_guard = (void *)guard;
}

#endif
