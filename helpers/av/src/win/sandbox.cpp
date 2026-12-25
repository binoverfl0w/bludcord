#include "../sandbox.hpp"

#include "win.hpp"

// What Windows offers that a decoder of strangers' videos and a voice call still live with.
void sandbox()
{
    // A corrupted heap ends us instead of carrying on with someone else's data in it.
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);

    // Only DLLs of Windows itself and those beside the program: libdave.dll is ours of Discord's.
    // AddDllDirectory() is never used, so there is no other place to look.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR);

    // A policy that cannot be set is no error: an older Windows simply does not have it, and the
    // call is not what a caller should hear about.
    //
    // Left out on purpose:
    // - dynamic code: Direct3D and Media Foundation drivers, and their shaders, compile code.
    // - binary signature: it would refuse libdave.dll, which Discord does not sign for us.
    // - Microsoft-only images and preferred system32: the same.
    // - fonts, system calls, win32k: nothing here needs them gone, and some codecs use GDI.
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY handles{};
    handles.RaiseExceptionOnInvalidHandleReference = 1;
    handles.HandleExceptionsPermanentlyEnabled = 1;
    SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy, &handles, sizeof handles);

    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
    extensions.DisableExtensionPoints = 1;
    SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &extensions, sizeof extensions);

    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    images.NoRemoteImages = 1;
    images.NoLowMandatoryLabelImages = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof images);

    // A job of our own with room for one process, this one: nothing can be started from here.
    if (HANDLE job = CreateJobObjectW(nullptr, nullptr)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)
            && AssignProcessToJobObject(job, GetCurrentProcess()))
            return;  // the handle stays open for as long as we live
        CloseHandle(job);
    }
}
