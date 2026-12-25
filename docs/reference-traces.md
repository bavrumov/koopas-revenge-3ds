# Checking the runtime against Ruffle

Both engines run the same instrumented bytecode, and the two traces are compared tick by tick.

1. `tools/py tools/instrument_swf.py orig/sharekoopa1.swf build/ref/koopa_trace.swf PRACTICE W1L1`.
   This places an invisible clip on those root frames. Every tick, its `enterFrame` does `_root.tk++` and traces `T<tk> y <player._y> j <jump._currentframe> lx <level._x>`.
2. **Ruffle:**
   - Serve the Ruffle self-hosted web build, `tools/ruffle_harness.html` and the instrumented SWF from one folder, for example with `python3 -m http.server`.
   - Open the page and fill `SCHED` with `{t, down: [keycodes], up: [...]}`. Each entry fires right after the trace for tick `t`, so it takes effect on tick `t+1`.
   - Click through the menus with real mouse clicks; synthetic pointer events don't reach Ruffle.
   - The traces collect in `TR`.
3. **Port:**
   - Run `tools/gen.py` on the instrumented SWF in a scratch copy of the repo, so the real `source/gen` is untouched.
   - Build the host and play the same inputs with `--keys`. The runtime logs `trace` lines through `plat_log`.
   - Key timing: if `T1` is logged with frame counter `c`, Ruffle's `t` corresponds to host `--keys` frame `c - 1 + t`.

## Results (2026-12-24, Ruffle nightly 2026-12-24)

- **Execution order:** creation order, newest first. With it, the training level matched Ruffle on every value of all 129 ticks compared.
  - Ordering by depth leaves jumps 32 px short.
  - Adding the clips of a sprite's first frame to the list only when that sprite first runs gets wall pushes wrong: on 53 ticks the level moves the wrong way after the koopa touches two walls at once.
- **Bowser's Castle 1 (W1L1): open divergence.**
  - The tracer is sampled at a different point in Ruffle's tick here: its values read like end-of-tick state, and the jump frame reads 10 where the port reads 11. With a one-tick shift, scroll matches on 113 of 133 ticks.
  - Ruffle holds the koopa still for one tick at the top of each fall. With that, its feet catch ledges and re-jump in mid-air, and the port misses those re-jumps.
  - Likely area: how `prevFrame()` and frame-script order behave in the jump clip's frame 10/11 loop.
