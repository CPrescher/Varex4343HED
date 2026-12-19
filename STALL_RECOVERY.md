# Varex4343HED dual-detector stall recovery

**2026-12-19-rc2** is a Windows server source candidate based on the 6 December 2026 code (9ba9176). The vendor XISL driver, frame layout, trigger settings, 50-slot buffers, serial filter and train ID assignment are unchanged. No installation or hardware test has been performed.

## What changes during a stall

Each streaming socket stays nonblocking. Connect attempts, header, pixels and any immediate retry share a two-second budget per frame. A timed-out partial frame is lost. The sender closes that connection and attempts a fresh connection for the next queued frame. A non-timeout failure on an existing socket may retry the same frame once within the remaining budget. The other detector has a separate sender. Synchronous hostname lookup can outlast the budget. Prefer numeric IPv4 targets. The separate initial connection when a target is configured has its own budget.

Two seconds is an engineering choice for testing at 10 Hz. The queue holds 46 jobs, about 4.6 seconds. A sustained outage or a receiver slower than the source can still cause drops. Both streams together carry 331.8 MB/s of pixels. Measure the actual throughput before changing the buffer count. A successful send means the local socket accepted all bytes. Only the receiver and DAQ can confirm delivery.

Frame descriptors are preallocated. The sender checks observed slot reuse before and after the pixel copy. A successful stop or a change of destination invalidates queued work. Repeating the same address and port requests a fresh connection and keeps queued frames. An already executing send can still finish on its original connection. The sender never reroutes that partial frame to a new target. This changes the treatment of trailing frames on explicit detector stop. Verify the end of each run.

## Build and validate on a test system

1. Keep the existing executable, DLL, command line, targets and logs together for rollback. Extract this candidate into a new directory. No driver installation is included.
2. Open Varex4343HED.sln using Visual Studio with the v142 C++ toolset and Windows 10 SDK. Build Varex4343HED in **Release x64**. From a Visual Studio Developer Command Prompt the equivalent command is

   ```bat
   msbuild Varex4343HED.sln /t:Varex4343HED /p:Configuration=Release /p:Platform=x64 /m
   ```

3. Use the machine's matching XISL runtime. Verify the application in a separate test directory. Running `x64\Release\Varex4343HED.exe --help` exits before detector initialization. Normal startup enumerates and starts all detectors. Avoid concurrent server instances on the same hardware.
4. Between runs on a test setup, use the existing arguments, including any reconnect-per-frame setting. Confirm the startup line contains `build=2026-12-19-rc2`. Record channel, system ID, detector index and streaming target. Verify both cameras against known exposures.
5. On a test receiver pause reads on one stream long enough to fill its socket buffer and exceed the send deadline. Restore reads and accept a new connection. Discard incomplete frames at EOF. Check for a send error, rising connection count, resumed complete frames, and uninterrupted peer progress. Test a normal trigger pause too. It must not restart either acquisition.
6. Verify stop, start, target change and individual restart. Compare both DAQ indices and final frames. Run a dual-detector soak beyond the previous failure interval. Start `./Watch-VarexMemory.ps1` from a separate Windows PowerShell window to log process and system counters to a timestamped CSV in the temporary directory every ten seconds. Press Ctrl+C to stop the monitor. If delivery, alignment or timing regress, stop the candidate between runs and restore the preserved application and arguments.

## Diagnose the next incident

At info level an independent monitor writes a line per active detector every five seconds. Counters accumulate over the detector object's lifetime. Ages are in milliseconds since the last event, or since startup of the acquisition until the first event. A silence of three seconds at sampling time triggers a warning. A pause in external triggers may be intentional. The monitor never resets hardware.

| Observation | Interpretation and action |
|---|---|
| callbacks rising, sends flat, queue growing | Check the receiver, network and target. Watch failed, connections and overruns. A timeout closes only that connection. |
| callbacks flat on one side | Confirm triggers for that detector. Check ready_errors, last_ready_error and metadata_errors. Inspect XISL and channel logs. |
| sends rising, DAQ empty | Check receiver framing, fresh Karabo rate timestamps, train ID acceptance and the DAQ. Compare raw_tid and assigned_tid. |
| no target | Restore that detector's streaming destination. |
| slot_fallback set | Check XISL destination slot progression and image freshness. |
| discarded increasing | Check explicit stop/start and destination changes. This counts flushed or rejected jobs. Stale copies are logged separately. |

Existing get-status and duplicate start commands retain their semantics. Status describes the commanded acquisition state. For deliberate recovery **between runs**, first confirm the zero-based server index. Use the existing stop followed by start from the control client, or the new single control message below for server index 1. The first field follows the existing control framing. Do not assume index 1 corresponds to CAM/1.

```text
det:1:restart_acquisition;
```

The new verb serializes stop and start under one detector's control lock. If the detector is idle, it skips the abort. A failed abort prevents a second start. After a successful abort, the server waits up to two seconds for callbacks on that handle to finish through SetReady. If a callback is still active, the detector remains idle and requires a later start request. Validate that the installed SDK stops dispatching old frame callbacks after a successful abort. Like existing start and stop messages it sends no reply. Confirm success in the log and received frames. It does not reload the driver, reset serial time, or unstick a vendor API call that never returns.

## Tests and limits

Run these commands from the source directory on Linux with GCC, then Valgrind for the leak check. The memory test needs about 1.6 GiB for application image storage.

```bash
bash tests/run.sh
bash tests/run.sh leaks
bash tests/run.sh memory
```

The tests use simulated XISL, serial and socket interfaces, and exercise the real nonblocking send loop with local pipes. The timeout test intentionally uses 150 ms. They cover one stalled receiver, peer progress, queue eviction and flushing, slot reuse, timeout reconnect, health reporting, restart with delayed callbacks, repeated target settings and abort failure. Memory checks include 500 full-size frames and 100,000 small frames per detector. The tests also demonstrate existing train ID skew and continued extrapolation during serial loss. Those timing issues require separate calibration and remain unresolved. Real Winsock, Windows compilation, driver behavior, detector synchronization and physical data quality need bench validation.
