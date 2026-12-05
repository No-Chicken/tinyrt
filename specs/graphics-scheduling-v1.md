# Optional RGB565, skipped render and clock interval

These optional imports belong to ABI 1, module `tinyrt`. The interpreter callback budget is at most 100,000 instructions for API Levels 1–3 and 125,000 at Level 4. A guest using them requires a core
revision that implements them; older hosts reject unknown imports. Existing
guests need no changes. The authoritative signatures are in `contracts`.

## Owned pixel frame

`draw_rgb565(x, y, w, h, ptr, len)` has six i32 parameters and an i32 result.
It requires DRAW permission and an active render callback. Width is 1..256,
height 1..240, coordinates are nonnegative, and the complete rectangle must fit
the initialized viewport. Length must be exactly `w*h*2`, at most 122,880 bytes.
Dimensions are bounded before multiplication. The entire guest address range
is checked before copying. Bytes are packed RGB565 little-endian, without
scaling or a stride. An immediate frame starts with draw_clear. API Levels 1–3 allow one image and 128 commands per frame. Level 4 allows two images and 144 commands. The combined pixel payload is capped at 122,880 bytes at every level.

Command kind 7 stores x/y/w/h and the byte offset of its image in the frame payload. `tinyrt_frame_t` owns `pixel_bytes` and
`pixels[122880]`; no guest pointer crosses the runtime boundary. Guest changes
after the import cannot alter the host copy. Rendering resets count and, when
the first command is emitted, pixel_bytes. Each emitted command is initialized;
unused command slots and the pixel payload tail are left untouched.
`pixel_bytes` is authoritative for a drawn frame; bytes after it are unused.

The C frame includes 144 command records and the owned maximum pixel payload;
allocate it using `sizeof(tinyrt_frame_t)` from the current host header. Runtime and manager
write directly into caller-owned, exclusively writable, unpublished storage;
neither owns an intermediate frame or retains the output pointer after the call.
Embedding products must place their display/queue buffers in suitable memory
and avoid automatic task-stack frame variables. Publish only after the complete
call succeeds with count greater than zero, including manager persistence.
On any failure with a non-NULL output, count becomes zero and other output
contents are unspecified; partial rendering is not rolled back. The previously
displayed frame must remain in separate owned storage. Guest failure still
poisons the instance. These host C storage rules do not change Guest ABI 1.

## Skip without copying pixels

`draw_skip()` requires DRAW permission and render stage, with no earlier
command or skip. No later drawing or repeated skip is allowed. It is the sole
render operation and does not require clear. An ordinary render that does
nothing remains an error.

A successful skipped render changes only output `count` to zero. The manager
also only changes the caller's count, and still applies successful KV
transaction/persistence rules. Consumers must ignore all other frame fields,
including stale pixel_bytes, and leave the previous display intact. A guest
may skip its first render; the host retains its current page/background.

## Bounded scheduling request

`clock_interval(ms)` requires CLOCK permission, accepts 1..1000, and is legal
only during init/event. Render, stop, negative, zero and excessive values fail
the callback. Each new runtime starts at 100 ms. `tinyrt_runtime_clock_interval_ms`
and its manager wrapper return the request for a running instance, otherwise
100 ms for NULL, not initialized, failed or stopped runtimes.

The product computes one next deadline after a completed callback and invokes
one event when due. It must not run a catch-up burst. This is a scheduling
request, not a real-time or frame-rate guarantee; each call retains the original
instruction budget. Guest CPU work, host pixel copying, display bandwidth and
owner-thread load all affect device performance.

## Heap telemetry and evidence

`tinyrt_runtime_memory_used()` counts the bounded runtime allocator's current
bytes. `tinyrt_runtime_memory_peak()` tracks its high-water since the latest
fresh runtime-system initialization, retains it through shutdown, and resets
at the next initialization. The manager's read-only wrappers return zero for
NULL. These values exclude caller-owned frames, manager/store allocations, allocator headers and
system thread/lock overhead; the limit stays 2 MiB.

Real WAMR tests check known RGB565 bytes, guest mutation after copy, the entire
maximum pixel payload, address/length/dimension overflow, viewport edges,
permission and signature rejection, stage misuse, repeated images, command
limits, skip mixing, clock boundaries/defaults and allocator cleanup. Packaged
manager integration checks pixels, no-copy skip sentinels and clock changes.
Host runner JSON reports pixel_bytes, pixel_crc32 and clock_interval_ms and explicit desktop `capture` serializes retained commands and `pixels_hex`. These tests do not substitute for device frame rate,
display byte order, task-stack high-water or BLE installation measurements.

## Scaled pixels and resources

`draw_rgb565_scaled(x,y,dst_w,dst_h,src_w,src_h,ptr,len)` has eight i32
parameters and an i32 result. DRAW/render requirements and the one-image limit
are shared with unscaled pixels. Source dimensions are 1..256 by 1..240;
length is exactly src_w*src_h*2. Positive destination dimensions and coordinates
must place the full destination inside the initialized viewport. The host uses
floor nearest-neighbor sampling: source_x=floor(dst_x*src_w/dst_w), similarly
y. Source bytes are copied once; no guest pointer reaches the display adapter.
Command kind 8 records source dimensions separately from destination x/y/w/h.

`asset_read(offset,ptr,len)` reads only the running package's
resources section during init/event, with at most 4096 bytes per call. It checks
both resource range and guest address before copying and returns len or -1.
Resource bytes are not writable and this API is not a private file filesystem.
The desktop runner reads the manifest resource file supplied by the SDK;
installation verifies the package before exposing its resources.

## Input and backend selection

`input_events(mask)` requires INPUT and runs during init or, from Level 10, event. The base mask is 0, 56, 64 or 120. Mask 56
selects touch press/move/release/cancel. Mask 64 selects KEY1 event 6 with x=1,
y=1 pressed/0 released, arg=0. Mask 120 combines them. Cancel clears held touch
and keys. Add 0x80 for motion or 0x100 for gamepad. At Level 12, add
`TINYRT_INPUT_EDGE_MASK` (0x200) to route edge touches to the guest. It also enables
the full touch lifecycle. A guest can call
`app_exit()` during an event to schedule a normal stop after the callback. The
host keeps a physical escape action independent of guest input.
`runtime_backend()` requires no permission and returns 0 for classic interpreter
or 1 for AOT. Guests may choose bounded work batches; this is not a speed metric.

## S31 帧租约与条带发送

双核宿主将 Guest 工作线程放在 Core 1，将 LVGL/栅格化线程放在 Core 0；单核宿主沿用默认调度。菜单 tick 和刷新周期不因应用改变。新帧通知唤醒 UI 线程，只有独占应用会话使用直接条带路径。

发布/获取使用宿主已有的帧队列与资源写时复制。渲染持有不可变帧租约，期间不能修改帧记录或资源快照。Host C 接口 `tinyrt_gfx_render_context_begin()` 在租约内校验一次记录和工作量，`tinyrt_gfx_render_context_region()` 每次仍检查目标区域边界；最后一条带发送完成后才能释放帧。该 context 不是 Guest API，不能跨帧保存。

共享纹理、无缩放/旋转的 sprite batch 使用逐行裁剪路径；其他变换使用通用渲染器。透明索引、调色板、资源快照和绘制顺序保持相同语义。应用报告本帧与上帧覆盖范围的并集；宿主再与圆屏可见区域相交。第一帧必须完整刷新。

现有两块内部 SRAM 条带交替使用：CPU 绘制另一块，等待上一块 DMA 完成，随后提交；绝不修改正在发送的缓冲。不额外分配两块 PSRAM 整帧，也不启用全局 PPA 或 TE 等待。是否增加这些路径应由单独测量决定。
