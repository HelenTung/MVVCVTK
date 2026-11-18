using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace Sec215
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct IO_COUNTERS
    {
        public ulong ReadOperationCount;
        public ulong WriteOperationCount;
        public ulong OtherOperationCount;
        public ulong ReadTransferCount;
        public ulong WriteTransferCount;
        public ulong OtherTransferCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct JOBOBJECT_BASIC_LIMIT_INFORMATION
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize;
        public UIntPtr MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    {
        public JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
        public IO_COUNTERS IoInfo;
        public UIntPtr ProcessMemoryLimit;
        public UIntPtr JobMemoryLimit;
        public UIntPtr PeakProcessMemoryUsed;
        public UIntPtr PeakJobMemoryUsed;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    internal struct STARTUPINFO
    {
        public int cb;
        public string lpReserved;
        public string lpDesktop;
        public string lpTitle;
        public int dwX;
        public int dwY;
        public int dwXSize;
        public int dwYSize;
        public int dwXCountChars;
        public int dwYCountChars;
        public int dwFillAttribute;
        public int dwFlags;
        public short wShowWindow;
        public short cbReserved2;
        public IntPtr lpReserved2;
        public IntPtr hStdInput;
        public IntPtr hStdOutput;
        public IntPtr hStdError;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct PROCESS_INFORMATION
    {
        public IntPtr hProcess;
        public IntPtr hThread;
        public int dwProcessId;
        public int dwThreadId;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct FILETIME
    {
        public uint dwLowDateTime;
        public uint dwHighDateTime;
    }

    public sealed class ProcessHandleIdentity
    {
        public IntPtr Handle { get; internal set; }
        public int Pid { get; internal set; }
        public string ImagePath { get; internal set; }
        public long CreationTicksUtc { get; internal set; }
        public bool ImageQueryOk { get; internal set; }
        public bool CreationQueryOk { get; internal set; }
        public int OpenError { get; internal set; }
        public bool IdentityComplete { get; internal set; }
    }

    public sealed class ProcessTerminateResult
    {
        public bool TerminateRequested { get; internal set; }
        public uint WaitResult { get; internal set; }
        public bool WaitConfirmed { get; internal set; }
        public bool WaitTimedOut { get; internal set; }
        public bool WaitFailed { get; internal set; }
    }

    public sealed class SuspendedProcess
    {
        public int Pid { get; internal set; }
        public IntPtr ProcessHandle { get; internal set; }
        public IntPtr ThreadHandle { get; internal set; }
        public string StartTimeUtc { get; internal set; }
        public string ExecutablePath { get; internal set; }
        public string CommandLine { get; internal set; }
    }

    public static class Native
    {
        private const uint CREATE_SUSPENDED = 0x00000004;
        private const uint CREATE_NO_WINDOW = 0x08000000;
        private const uint PROCESS_QUERY_LIMITED_INFORMATION = 0x1000;
        private const uint PROCESS_SET_QUOTA = 0x0100;
        private const uint PROCESS_TERMINATE = 0x0001;
        private const uint SYNCHRONIZE = 0x00100000;
        private const uint WAIT_OBJECT_0 = 0x00000000;
        private const uint WAIT_TIMEOUT = 0x00000102;
        private const uint WAIT_FAILED = 0xFFFFFFFF;
        private const uint JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x2000;
        private const int JobObjectExtendedLimitInformation = 9;

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr CreateJobObject(IntPtr lpJobAttributes, string lpName);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool SetInformationJobObject(IntPtr hJob, int infoClass, IntPtr lpInfo, uint cbInfo);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AssignProcessToJobObject(IntPtr hJob, IntPtr hProcess);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool IsProcessInJob(IntPtr hProcess, IntPtr hJob, out bool result);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool TerminateJobObject(IntPtr hJob, uint exitCode);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr hObject);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool QueryInformationJobObject(IntPtr hJob, int infoClass, IntPtr lpInfo, uint cbInfo, out uint returnLength);

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern bool CreateProcessW(
            string lpApplicationName,
            StringBuilder lpCommandLine,
            IntPtr lpProcessAttributes,
            IntPtr lpThreadAttributes,
            bool bInheritHandles,
            uint dwCreationFlags,
            IntPtr lpEnvironment,
            string lpCurrentDirectory,
            ref STARTUPINFO lpStartupInfo,
            out PROCESS_INFORMATION lpProcessInformation);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern uint ResumeThread(IntPtr hThread);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool TerminateProcess(IntPtr hProcess, uint exitCode);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern uint WaitForSingleObject(IntPtr hHandle, uint milliseconds);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool GetExitCodeProcess(IntPtr hProcess, out uint exitCode);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool GetProcessTimes(IntPtr hProcess, out FILETIME creation, out FILETIME exit, out FILETIME kernel, out FILETIME user);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint access, bool inheritHandle, int pid);

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern bool QueryFullProcessImageNameW(IntPtr hProcess, uint flags, StringBuilder exeName, ref uint size);

        public static IntPtr CreateKillOnCloseJob()
        {
            IntPtr job = CreateJobObject(IntPtr.Zero, null);
            if (job == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), "CreateJobObject");
            var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            int size = Marshal.SizeOf(typeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION));
            IntPtr buffer = Marshal.AllocHGlobal(size);
            try
            {
                Marshal.StructureToPtr(info, buffer, false);
                if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, buffer, (uint)size))
                {
                    int err = Marshal.GetLastWin32Error();
                    CloseHandle(job);
                    throw new Win32Exception(err, "SetInformationJobObject(KILL_ON_JOB_CLOSE)");
                }
            }
            finally { Marshal.FreeHGlobal(buffer); }
            return job;
        }

        public static void Assign(IntPtr job, IntPtr processHandle)
        {
            if (!AssignProcessToJobObject(job, processHandle))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "AssignProcessToJobObject");
        }

        public static bool IsInJob(IntPtr processHandle, IntPtr job)
        {
            bool result;
            if (!IsProcessInJob(processHandle, job, out result))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "IsProcessInJob");
            return result;
        }

        public static void TerminateJob(IntPtr job, uint exitCode)
        {
            if (!TerminateJobObject(job, exitCode))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "TerminateJobObject");
        }

        public static int[] GetJobProcessIds(IntPtr job)
        {
            int capacity = 512;
            int bytes = 8 + IntPtr.Size * capacity;
            IntPtr buffer = Marshal.AllocHGlobal(bytes);
            try
            {
                for (int i = 0; i < bytes; i++) Marshal.WriteByte(buffer, i, 0);
                uint returned;
                if (!QueryInformationJobObject(job, 3, buffer, (uint)bytes, out returned))
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "QueryInformationJobObject(JobObjectBasicProcessIdList)");
                int assigned = Marshal.ReadInt32(buffer, 0);
                int listed = Marshal.ReadInt32(buffer, 4);
                int count = Math.Min(assigned, listed);
                int[] pids = new int[count];
                for (int i = 0; i < count; i++)
                {
                    IntPtr p = Marshal.ReadIntPtr(buffer, 8 + i * IntPtr.Size);
                    pids[i] = p.ToInt32();
                }
                return pids;
            }
            finally { Marshal.FreeHGlobal(buffer); }
        }

        public static SuspendedProcess CreateSuspended(string executable, string arguments, string workingDirectory)
        {
            var si = new STARTUPINFO();
            si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
            PROCESS_INFORMATION pi;
            string cmd = "\"" + executable + "\"";
            if (!string.IsNullOrWhiteSpace(arguments)) cmd += " " + arguments;
            var sb = new StringBuilder(cmd);
            if (!CreateProcessW(null, sb, IntPtr.Zero, IntPtr.Zero, false, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                IntPtr.Zero, string.IsNullOrWhiteSpace(workingDirectory) ? null : workingDirectory, ref si, out pi))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "CreateProcessW(CREATE_SUSPENDED)");
            try
            {
                var process = Process.GetProcessById(pi.dwProcessId);
                string path = GetProcessPath(pi.hProcess);
                return new SuspendedProcess
                {
                    Pid = pi.dwProcessId,
                    ProcessHandle = pi.hProcess,
                    ThreadHandle = pi.hThread,
                    StartTimeUtc = process.StartTime.ToUniversalTime().ToString("o"),
                    ExecutablePath = path,
                    CommandLine = cmd
                };
            }
            catch
            {
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                throw;
            }
        }

        public static void Resume(SuspendedProcess process)
        {
            if (ResumeThread(process.ThreadHandle) == uint.MaxValue)
                throw new Win32Exception(Marshal.GetLastWin32Error(), "ResumeThread");
        }

        public static bool WaitForExit(SuspendedProcess process, int milliseconds)
        {
            uint result = WaitForSingleObject(process.ProcessHandle, (uint)Math.Max(0, milliseconds));
            if (result == 0) return true;
            if (result == 258) return false; // WAIT_TIMEOUT
            throw new Win32Exception(Marshal.GetLastWin32Error(), "WaitForSingleObject");
        }

        public static uint GetExitCode(SuspendedProcess process)
        {
            uint code;
            if (!GetExitCodeProcess(process.ProcessHandle, out code))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "GetExitCodeProcess");
            return code;
        }

        public static void Close(SuspendedProcess process)
        {
            if (process == null) return;
            if (process.ThreadHandle != IntPtr.Zero) CloseHandle(process.ThreadHandle);
            if (process.ProcessHandle != IntPtr.Zero) CloseHandle(process.ProcessHandle);
        }

        public static void Kill(SuspendedProcess process)
        {
            if (process == null) return;
            if (process.ProcessHandle != IntPtr.Zero) TerminateProcess(process.ProcessHandle, 1);
        }

        public static void CloseJob(IntPtr job)
        {
            if (job != IntPtr.Zero) CloseHandle(job);
        }

        public static bool IsProcessAlive(int pid)
        {
            try { using (var p = Process.GetProcessById(pid)) return !p.HasExited; }
            catch { return false; }
        }

        public static string GetProcessPathByPid(int pid)
        {
            IntPtr h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid);
            if (h == IntPtr.Zero) return null;
            try { return GetProcessPath(h); }
            finally { CloseHandle(h); }
        }

        public static string GetProcessStartTimeByPid(int pid)
        {
            try { return Process.GetProcessById(pid).StartTime.ToUniversalTime().ToString("o"); }
            catch { return null; }
        }

        public static bool IsPidInJob(IntPtr job, int pid)
        {
            IntPtr h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid);
            if (h == IntPtr.Zero) return false;
            try { return IsInJob(h, job); }
            finally { CloseHandle(h); }
        }

        public static ProcessHandleIdentity OpenProcessIdentity(int pid, bool includeTerminate)
        {
            uint access = PROCESS_QUERY_LIMITED_INFORMATION;
            if (includeTerminate) access |= PROCESS_TERMINATE | SYNCHRONIZE;
            IntPtr h = OpenProcess(access, false, pid);
            var result = new ProcessHandleIdentity
            {
                Handle = h,
                Pid = pid,
                ImagePath = null,
                CreationTicksUtc = 0,
                ImageQueryOk = false,
                CreationQueryOk = false,
                OpenError = (h == IntPtr.Zero ? Marshal.GetLastWin32Error() : 0),
                IdentityComplete = false
            };
            if (h == IntPtr.Zero) return result;
            try
            {
                result.ImagePath = GetProcessPath(h);
                result.ImageQueryOk = !string.IsNullOrWhiteSpace(result.ImagePath);
                FILETIME creation, exit, kernel, user;
                if (GetProcessTimes(h, out creation, out exit, out kernel, out user))
                {
                    long fileTime = ((long)creation.dwHighDateTime << 32) | (uint)creation.dwLowDateTime;
                    try
                    {
                        result.CreationTicksUtc = DateTime.FromFileTimeUtc(fileTime).Ticks;
                        result.CreationQueryOk = result.CreationTicksUtc > 0;
                    }
                    catch { result.CreationTicksUtc = 0; result.CreationQueryOk = false; }
                }
                result.IdentityComplete = (result.ImageQueryOk && result.CreationQueryOk);
                if (!result.IdentityComplete)
                {
                    CloseHandle(h);
                    result.Handle = IntPtr.Zero;
                }
                return result;
            }
            catch
            {
                if (h != IntPtr.Zero) CloseHandle(h);
                result.Handle = IntPtr.Zero;
                result.IdentityComplete = false;
                return result;
            }
        }

        public static ProcessTerminateResult TerminateProcessByHandle(IntPtr hProcess, uint exitCode, int waitMs)
        {
            var result = new ProcessTerminateResult
            {
                TerminateRequested = false,
                WaitResult = WAIT_FAILED,
                WaitConfirmed = false,
                WaitTimedOut = false,
                WaitFailed = true
            };
            if (hProcess == IntPtr.Zero) return result;
            result.TerminateRequested = TerminateProcess(hProcess, exitCode);
            result.WaitResult = WaitForSingleObject(hProcess, (uint)Math.Max(0, waitMs));
            result.WaitConfirmed = (result.WaitResult == WAIT_OBJECT_0);
            result.WaitTimedOut = (result.WaitResult == WAIT_TIMEOUT);
            result.WaitFailed = (result.WaitResult == WAIT_FAILED);
            return result;
        }

        public static void CloseProcessHandle(IntPtr hProcess)
        {
            if (hProcess != IntPtr.Zero) CloseHandle(hProcess);
        }

        private static string GetProcessPath(IntPtr processHandle)
        {
            var sb = new StringBuilder(4096);
            uint size = (uint)sb.Capacity;
            if (!QueryFullProcessImageNameW(processHandle, 0, sb, ref size)) return null;
            return sb.ToString(0, (int)size);
        }
    }
}
