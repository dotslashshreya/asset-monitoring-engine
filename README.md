# asset-monitoring-engine

A small C++20 engine that runs the loop at the heart of CMMS and IoT remote-monitoring
software: sensor readings come in, unusual behaviour is spotted, work orders go out, and
preventive maintenance stays on schedule.

It monitors pumps, air handlers and elevators. Each asset type has its own failure rules.
The input is a CSV feed or a built-in simulator. The command-line program, `assetd`, prints
alerts as they happen, then the maintenance schedule, and writes every work-order event to a
CSV log.

```
 readings.csv / simulator
          |
   [reader thread]      parse + validate, count bad lines
          |
   BlockingQueue<SensorReading>       bounded: back-pressure
          |
   [evaluator thread]
          |
   AssetRegistry ----> Asset::ingest()   RingBuffer<double> per metric
                         |               Pump / HVACUnit / Elevator rules
                         | Alert (new or escalated conditions only)
                         v
   MaintenanceScheduler   backlog:     priority_queue by (due, severity)
                          PM calendar: priority_queue by next due
                         |
   WorkOrderSink ----> CsvWorkOrderLog (RAII FileHandle) -> work_orders.csv
```

## Quick start

You need CMake 3.25 or newer, a C++20 compiler and an internet connection the first time
(GoogleTest is downloaded at configure time, pinned by SHA-256). Tested with GCC 15 on
Ubuntu under WSL2. On Windows, build inside WSL.

```sh
cmake --preset asan            # or: debug, release, tsan
cmake --build --preset asan
ctest --preset asan
./build/asan/assetd --feed data/readings.csv
./build/asan/assetd --simulate 192 --seed 7
```

Excerpt from running it on the sample feed (`data/readings.csv`, 12 hours, 7 assets):

```
2026-12-01 08:00  PM       ELV-1  WO-1001 opened, due 2026-11-29 07:00: Elevator PM: safety inspection ...
2026-12-01 13:15  MEDIUM   P-101  Vibration averaging 4.5 mm/s is in ISO 10816 zone C: check bearings and alignment
                                  -> WO-1003 opened as MEDIUM, due 2026-12-04 13:15
2026-12-01 14:00  CRITICAL P-103  Discharge pressure 0.37 bar: pump has lost prime or is running dry
                                  -> WO-1005 opened as CRITICAL, due 2026-12-01 15:00
2026-12-01 16:00  HIGH     P-101  Vibration averaging 7.2 mm/s is in ISO 10816 zone D: bearing damage likely
                                  -> WO-1003 escalated to HIGH, due 2026-12-02 16:00

Summary
  readings      1029 accepted, 3 malformed, 1 unknown asset, 1 unknown metric
  alerts        8
  work orders   6 corrective opened, 2 escalated, 0 duplicate alerts folded in, 2 preventive

Maintenance schedule: 8 open work orders in dispatch order (earliest due, then most severe)
  WO       DUE               STATUS   PRIORITY  ASSET  TYPE        DESCRIPTION
  WO-1001  2026-11-29 07:00  OVERDUE  LOW       ELV-1  preventive  Elevator PM: safety inspection ...
  WO-1005  2026-12-01 15:00  OVERDUE  CRITICAL  P-103  corrective  Discharge pressure 0.37 bar: ...
  ...
```

## Design choices

### Ownership and polymorphism

- **`Asset` is an abstract base with pure virtual `evaluate()`, `metrics()` and
  `pm_checklist()`.** Each subclass supplies only its rules. The base class keeps what all
  assets share (rolling windows, alert de-duplication) in a non-virtual `ingest()` that
  calls the virtual hook: the template-method pattern.
- **The destructor is virtual** because assets are deleted through `unique_ptr<Asset>`.
  Deleting a `Pump` through a base pointer without it is undefined behaviour. A test checks
  that the derived destructor runs.
- **`Asset` deletes copy and move.** An asset is an identity object. Copying one would slice
  the derived part and duplicate its sensor history.
- **`unordered_map<string, unique_ptr<Asset>>` in `AssetRegistry`.** The type states that the
  registry is the single owner. Every reading needs an O(1) lookup by id. Each asset sits in
  its own heap allocation, so its address doesn't change when the map rehashes, and the
  `Asset&` handed out stays valid (tested with 2,000 inserts).
- **The registry is move-only** because `unique_ptr` is. `load_inventory()` returns it by
  value, so ownership of the whole fleet moves out without copying a single asset.
- **Rolling windows are created on a metric's first reading, not in the constructor.** A
  base-class constructor can't call the derived `metrics()`, because virtual dispatch
  doesn't reach the derived class until the derived constructor runs.

### `RingBuffer<T>`: why hand-written instead of `std::deque`

- **The semantics match the job.** "The last N readings" means fixed capacity with
  overwrite-oldest. A `deque` grows without limit and allocates in chunks as it goes.
  `RingBuffer` makes one allocation in its constructor and none after that, which suits the
  hot ingest path.
- **Raw storage with `std::construct_at` / `std::destroy_at`.** `T` doesn't need a default
  constructor, and slots past `size()` hold no object at all.
- **Rule of five, done carefully:**
  - The copy constructor cleans up by hand if an element copy throws. The destructor never
    runs for an object whose constructor threw.
  - Copy assignment uses copy-and-swap for the strong guarantee.
  - The moves are `noexcept`, so `std::vector<RingBuffer>` moves elements on reallocation
    instead of copying them.
- **Copy operations are constrained with `requires std::copy_constructible<T>`.** So
  `RingBuffer<unique_ptr<int>>` correctly reports that it can't be copied.
- **`rb.push(rb.front())` on a full buffer is safe.** The new value is built before the
  oldest slot is destroyed. A test with heap-allocated strings lets AddressSanitizer catch it
  if that ever regresses.
- **It is reused as the `BlockingQueue`'s storage**, so the queue never allocates after
  construction either.

### Two threads and a queue

- **A reader thread handles I/O and parsing; an evaluator thread runs the rules and the
  scheduling.** A bounded `BlockingQueue` sits between them. Because it is bounded, a fast
  feed blocks instead of growing memory when evaluation falls behind (back-pressure).
- **Only the evaluator touches the registry and the scheduler, so neither needs a lock.** The
  queue is the only shared object. The simulator copies what it needs from the registry in
  its constructor, before the threads start.
- **`unique_lock` for condition-variable waits** (`wait` must unlock and relock), and
  `lock_guard` everywhere else. Waits take a predicate, which handles spurious wakeups.
  Notifications happen after unlocking, so the woken thread doesn't immediately block on the
  mutex.
- **`close()` signals the end of the stream.** Pops drain what's left and then return
  `nullopt`, so no special "poison pill" reading is needed.
- **Errors cross threads as `std::exception_ptr`, rethrown on the calling thread after both
  joins.** If the evaluator fails, it closes the queue. Otherwise a reader blocked on a full
  queue would wait forever. A test pins this down with a capacity-1 queue and an endless feed.
- **`std::jthread`.** A `std::thread` that is still joinable when destroyed calls
  `std::terminate`, which is easy to hit on an exception path. `jthread` joins in its
  destructor.

### The scheduler

- **Two `std::priority_queue`s, each with its own comparator.** The backlog orders by due
  time, then severity, then id. The PM calendar orders by next due time, so checking for due
  PMs costs O(1) instead of a scan of the fleet. The comparators look inverted because
  `priority_queue` is a max-heap.
- **Earliest deadline first.** Severity is folded into the due date through a response SLA
  (Critical 1 h, High 24 h, Medium 72 h, Low 7 days), so one ordering handles both urgency
  and age. The trade-off: an overdue routine PM sorts ahead of a brand-new Critical. A real
  dispatcher would override that, or the comparator could order by severity first, which is
  a one-line change.
- **`priority_queue` has no decrease-key.** When a work order escalates, a new versioned
  entry is pushed and the old one goes stale. Stale entries are skipped on the way out and
  purged once they outnumber live ones. This is "lazy deletion", the same trick Dijkstra
  implementations use.
- **One open corrective work order per asset and metric.** A more severe alert escalates it
  (higher priority, due date only ever moves earlier). An equal or milder one is folded in.
- **An asset months behind on PM gets one work order**, not one per missed interval.
- **`std::chrono` throughout.** Event time is the feed's own timestamps (`sys_seconds`) and
  never the wall clock, so runs are deterministic and replayable. Intervals and SLAs are
  `std::chrono::hours`, so mixing up units is a compile error.

### Detection rules

- **Rolling means for trends, instantaneous limits for safety trips.** Averaging filters out
  noise: the single 9.5 mm/s spike on P-102 in the sample feed raises nothing. A pump running
  dry, though, alerts on its first bad reading.
- **Trend rules wait for a full window.** A unit test found that in a half-filled window one
  spike carried a third of the weight and could trip an alert on its own.
- **An alert fires only for a new or escalated condition.** A healthy reading clears it, so a
  relapse alerts again and a persistent fault doesn't flood the console.
- **Thresholds come from real practice:** ISO 10816-3 vibration zones for pumps, and the
  ±13 mm leveling tolerance accessibility codes set for elevators.

### Work orders, RAII and exception safety

- **`FileHandle` owns a `FILE*`.** The constructor opens or throws `std::system_error`, the
  destructor closes, and the type is move-only. `close()` exists as well because `fclose`
  can fail (when flushing to a full disk, say) and a destructor must not throw.
- **If `CsvWorkOrderLog`'s constructor throws after its `FileHandle` member is built, the
  member's destructor still runs.** A test checks this against `/dev/full` under
  LeakSanitizer.
- **Each row is built in memory before anything is written, and flushed per event.** Running
  out of memory while building a row writes nothing, and rows already logged survive the
  program crashing. A disk that fills up mid-write can still cut a row short; that failure
  is reported as an exception.
- **The scheduler records to the sink before changing its own state.** If the write fails,
  nothing changes and no work-order id is used up. That's the strong exception guarantee,
  and it is tested with a sink that throws on demand.
- **Configuration errors are fatal; feed errors are not.** A bad inventory row stops startup
  with its file and line number. A bad sensor line is counted and skipped, because one bad
  sample from a field device shouldn't stop monitoring for the whole site.

### Build and test

- CMake presets for `debug`, `release`, `asan` (AddressSanitizer + UBSan, LeakSanitizer
  included) and `tsan` (ThreadSanitizer).
- Warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast ...`) are errors in the
  sanitizer and release presets. They sit on an interface target, so they apply to this
  project's code and not to GoogleTest.
- 91 GoogleTest cases covering the ring buffer's lifetime rules, queue blocking and close
  semantics, each asset's rules, the scheduler's ordering, escalation and exception
  guarantee, the RAII file wrapper, the feed parser, and the threaded pipeline (including
  that it matches single-threaded processing exactly).
- GitHub Actions runs all of it under ASan + UBSan, TSan and a Release build. It also runs
  the CLI under the sanitizers, so a leak or race in the app fails CI too.

## Input formats

`data/assets.csv`: the inventory.

```
id,type,name,location,pm_interval_hours,last_service
P-101,pump,Chilled water pump 1,Plant room B1,720,2026-11-20T08:00
```

`type` is `pump`, `hvac` or `elevator`. The first PM is due one interval after `last_service`.

`data/readings.csv`: the feed. `tools/make_sample_feed.py` regenerates it.

```
timestamp,asset_id,metric,value
2026-12-01T08:00,P-101,vibration_mm_s,2.27
```

| Type     | Metrics                                                      |
|----------|--------------------------------------------------------------|
| pump     | `vibration_mm_s`, `discharge_pressure_bar`, `bearing_temp_c` |
| hvac     | `supply_air_temp_c`, `filter_dp_pa`, `compressor_current_a`  |
| elevator | `door_cycle_ms`, `leveling_error_mm`, `motor_temp_c`         |

`assetd --help` lists every option: window size, PM lead time, queue size, simulator seed
and so on.

## Layout

```
include/assetd/   public headers (ring_buffer.hpp and blocking_queue.hpp are header-only templates)
src/              library implementation
app/main.cpp      the assetd CLI
tests/            GoogleTest suite
data/             sample inventory and feed
tools/            sample-feed generator
```

## What I'd add next

- A TCP ingestion server as another `ReadingSource`.
- SQLite storage as another `WorkOrderSink`. The interface is already the seam.
- Work-order completion events in the feed, so the backlog shrinks and SLA breaches can be
  reported.
- Per-asset thresholds in the inventory, and hysteresis on the clear condition.
- A small web dashboard over the backlog.
- An MSVC job in CI.
