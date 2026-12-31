.. _Orchestration:

====================================
Simulation Orchestration
====================================

ChampSim's simulation loop is itself modular. The orchestrator knows nothing about
instructions, cores, or traces: it ticks *operables*, asks *phase controllers* when the
run is done, and reports progress through *listeners*. Work flows from *packet producers*
into *packet consumers* as opaque **packets** — instructions for a core, but equally
packets for a network consumer or records for a memory-stream consumer. With the right
modules defined, an explicit configuration can assume any shape (an OoO CPU simulator,
a memory-only system, a network simulator) without modifying ChampSim source.

The legacy configuration format hides all of this: it always builds the classic
out-of-order CPU simulator with the default orchestration modules.

------------------------------------------
The Simulation Loop
------------------------------------------

Each cycle, the orchestrator:

1. Ticks a global picosecond clock by the smallest clock period among the operables (see
   :ref:`Orch_Discovery`) and lets every operable catch up to it (``operable::operate_on``).
   Operables in slower clock domains naturally run on fewer ticks.
2. Sums the *progress* returned by every ``operate()`` call and passes it to every phase
   controller's ``advance()``.
3. Acts on each controller's returned status: **CONTINUE** keeps ticking; **COMPLETE** means
   a phase ended, so it collects that phase's statistics and calls ``advance()`` again to
   begin the next; **DONE** retires that controller; **ABORT** stops the run early. The run
   ends once every controller is DONE.

A phase controller owns *both* edges of its phases: ``advance()`` begins the next phase
(setting each governed module's warmup flag before that phase's first simulated cycle) and,
on completion, ends it. The orchestrator never begins or ends a phase itself — it only ticks
operables, calls ``advance()``, and collects a completed phase's statistics.

Phases are described by ``champsim::phase_info``: a name, an ``is_warmup`` flag, an
``roi`` flag, and a length denominated in **each consumer's own progress unit**
(instructions for a core). ``roi`` decides whether the controller keeps what that phase
measured; it defaults to ``!is_warmup``, and setting it explicitly allows unmeasured
non-warmup phases (e.g. a fast-forward region between warmup and the measured region).
A phase appears in the results exactly when its ``roi`` is set.

A measured phase reports two sets of statistics. ``sim`` covers the whole phase, which runs
until its last consumer reaches the phase length. ``roi`` holds one collection per consumer,
keyed by the consumer's name: what every governed module reported at the moment that consumer
reached the phase length. A consumer that finishes early keeps running, so the two agree only
for the last consumer to finish.

------------------------------------------
Packets: Producers and Consumers
------------------------------------------

A **packet** is one discrete unit of work. Producers produce packets; consumers execute them.
The orchestration layer never sees the packet type — a consumer and its producers agree on
it by construction.

Packet producers
^^^^^^^^^^^^^^^^^^^^

``champsim::modules::packet_producer`` is the base contract every producer satisfies: the
packet-agnostic lifecycle plus the producer identity stamped on its packets:

.. code-block:: cpp

    struct packet_producer {
      virtual bool eof() const = 0;              // no more packets, ever
      virtual std::string describe() const;      // e.g. the trace path, for reports
      uint32_t producer_id() const;                // which producer produced the packet
      const std::string& producer_group() const;   // the "producer_group" sharing label, if any
    };

The typed pull protocol lives on a template subclass:

.. code-block:: cpp

    template <typename Packet>
    struct typed_packet_producer : packet_producer {
      virtual const Packet* peek() = 0;   // next packet without consuming; nullptr = none now
      virtual void consume() = 0;        // discard the peeked packet
      std::optional<Packet> next();       // peek + consume in one step
    };

``peek()`` is always safe to call — a null return is the emptiness signal, so exhausted
and empty producers need no special-casing. Paced consumers can ``peek()`` a packet, wait
until it is due, and only then ``consume()`` it.

``champsim::modules::instruction_producer`` extends ``typed_packet_producer<ooo_model_instr>``
with the execution-driven feedback hooks (``retire_instruction``, ``squash_instruction``,
``branch_mispredict``). The hooks are part of the interface, but the shipped core does not
call them. It is the registered interface a core attaches; the shipped
``INSTRUCTION_PRODUCER`` model reads a trace file:

* ``trace_file`` (string) — path to the trace
* ``producer_group`` (optional string) — sharing label: producers with the same label share
  one producer id; unlabeled producers each get their own
* ``cloudsuite``, ``repeat`` (optional booleans)

A cloudsuite record carries its own address space, which takes the place of the producer id.
Its two ``asid`` bytes are SPARC address space identifiers: the first belongs to the
instruction fetch (``0x80`` for the primary context, ``0x04`` for the nucleus, i.e. trap
handlers) and selects the address space; the second belongs to the data access. Because the
values are the same in every trace, cores running cloudsuite traces share memory. That is
what the per-core traces of one captured system need; traces of unrelated cloudsuite
workloads run together are merged into one address space too.

Producers are declared as ``children`` of their consumer and are bound to it after
construction. A core with several producers takes instructions from them in declaration
order, and moves on to the next one only when the one before it has none to give, which for
a trace is its end. A repeating trace has no end, so a producer declared after one is never
read.

A producer model of your own inherits ``instruction_producer`` (``inc/instruction_producer.h``),
takes a ``ModuleBuilder`` in its constructor, implements ``peek``, ``consume`` and ``eof``, and
is registered like any other module. Put its source file in ``src/``:

.. code-block:: cpp

    static champsim::modules::instruction_producer::register_module<my_producer> reg("MY_PRODUCER");

The core relies on each instruction it is handed:

* Build the instruction from a trace record (``input_instr``, in ``inc/trace_instruction.h``)
  and the origin to stamp on it:
  ``ooo_model_instr{champsim::origin{consumer, producer_id()}, record}``, where ``consumer`` is
  ``static_cast<champsim::origin::id_type>(consumer_->consumer_id())``.
* ``consumer_``, the consumer the producer feeds, is null while the producer is constructed
  and set before the first ``peek()``.
* Set ``instr_id``. Among all the instructions fed to one core the ids must be unique and
  increase in the order the instructions are handed over. The trace reader numbers its
  instructions from a counter of its own, so do not put a trace producer and a producer that
  numbers its instructions separately on the same core.
* Set ``branch_target`` on a taken branch. The trace reader takes it from the ``ip`` of the
  instruction that follows.

Packet consumers
^^^^^^^^^^^^^^^^^^^^

Any module that executes packets inherits the ``champsim::modules::packet_consumer``
mixin. It is the orchestration layer's entire view of "the thing doing work":

.. code-block:: cpp

    struct packet_consumer {
      int consumer_id() const;                     // hardware-context id, framework-assigned
      virtual uint64_t sim_progress() const;       // packets completed in the current phase
      virtual bool producers_eof() const;             // all attached producers exhausted
      virtual consumer_health check_health(uint64_t elapsed);  // periodic self-check
      virtual void reset_health();                 // re-baseline at phase start
      // report formatting: producer_finish_message, phase_complete_message
    };

**Health is the consumer's own judgment.** The consumer knows its expected progress rate
(a core knows what a plausible IPC floor is; a packet injector knows its schedule), so the
phase controller delegates the liveness decision to ``check_health``: it is called every
``health_period`` cycles, and a ``stalled`` verdict aborts the run. ``core_module``
implements the instruction-rate policy.

Consumer ids are framework-assigned by enumerating consumers in declaration order, dense
from 0; they are never set in a configuration. The consumer count — derived automatically
by counting the consumers in the config — sizes per-consumer tables such as ``ship`` and
``drrip`` replacement state. A module reads it in its constructor with
``builder.get_parameter<std::size_t>("num_consumers", true, 1)``.

------------------------------------------
Phase Controllers
------------------------------------------

A phase controller decides when a phase is complete and when a run is unhealthy. It is
an ordinary module (interface ``phase_controller``, parent: the environment):

.. code-block:: cpp

    struct phase_controller {
      enum class status { CONTINUE, COMPLETE, ABORT, DONE };
      // The sole driver; owns both phase edges. Returns CONTINUE (keep ticking), COMPLETE
      // (a phase ended — the orchestrator takes the stats it collected, then calls advance()
      // again to begin the next), DONE (no phases remain — stop clean), or ABORT (deadlock).
      virtual status advance(long progress) = 0;
      virtual const phase_info& phase() const = 0;                     // the phase now running
      virtual std::vector<unsigned> newly_completed_consumers() const = 0;
      const std::vector<module_lifecycle*>& governed_modules() const;  // the set it governs
      std::optional<phase_stats> take_phase_stats();                   // what a measured phase reported
    };

A controller model of your own inherits ``phase_controller`` (``inc/phase_controller.h``) and
is registered with ``champsim::modules::phase_controller::register_module``; put its source
file in ``src/``. Its constructor passes the environment and the governed set to the base
class. An empty set stands for every ``module_lifecycle`` module built so far:

.. code-block:: cpp

    explicit my_controller(champsim::modules::ModuleBuilder builder)
        : phase_controller(builder.get_parent<champsim::modules::environment_module>(),
                           builder.has_parameter("governs") ? builder.get_parameter<std::vector<champsim::module_lifecycle*>>("governs")
                                                            : std::vector<champsim::module_lifecycle*>{})
    {
    }

``advance()`` drives the governed modules through protected members of the base class. Without
these calls the modules are never reset and no statistics are collected:

* ``begin_phase_on_modules(phase)`` when a phase begins.
* ``finish_consumer_on_modules(phase, consumer_id)`` when a governed consumer finishes the
  phase; it records that consumer's ``roi`` statistics.
* ``end_phase_on_modules(phase)`` when the phase ends, before ``advance()`` returns COMPLETE.
* ``governed_consumers()`` lists the packet consumers among the governed modules, for reading
  ``sim_progress()`` and ``producers_eof()`` and for calling ``reset_health()`` and
  ``check_health()``.

Override ``print_phase_plan()`` to print the plan at startup.

The base class does not check that the governed set holds a packet consumer or that the
controller has a phase to run; a controller of your own makes those checks itself. The
threshold the environment derives for deadlock detection is read with
``get_deadlock_cycles()`` on the environment. The environment sets it once every module is
built, so read it in ``advance()``, not in the constructor.

The generic shipped model is ``PHASE_CONTROLLER``. It is packet-agnostic and owns its own
phase plan plus these generic mechanics over its governed set:

* **Completion** — a consumer completes when its ``sim_progress()`` delta reaches the
  phase length (in its own packet unit), or when all of its producers are at end-of-stream.
* **Deadlock** — ``deadlock_cycles`` consecutive zero-progress cycles abort the run. Work
  that is scheduled but retires nothing (an in-flight DRAM refresh) reports itself through
  ``operate()``'s progress, so a plain zero-progress count is sufficient.
* **Health** — every ``health_period`` cycles each governed consumer's ``check_health``
  runs; a ``stalled`` verdict aborts.

Parameters::

    {
        "name": "pc", "module": "phase_controller", "model": "PHASE_CONTROLLER",
        "deadlock_cycles": 500,
        "health_period": 10000000,
        "eof_policy": "complete_all",
        "warmup_length": "$warmup_instructions",
        "simulation_length": "$simulation_instructions"
    }

A configuration that refers to ``$simulation_instructions`` takes its simulation length from
``-i``, so running it without ``-i`` is an error.

``health_period`` defaults to 10000000. ``deadlock_cycles`` defaults to 500000 times the
ratio, rounded down, of the fastest clock frequency to the slowest among the cores, caches,
page-table walkers and memory controller, in either format: 1000000 for the default
configuration. The explicit format takes every operable module into the ratio. A configured
``deadlock_cycles`` must be at least 1.

By default a trace producer replays (``repeat: true``): it reopens the trace at the end and
never signals end-of-stream, so it feeds instructions until the consumer reaches the phase
length. ``eof_policy`` matters only for a *finite* producer that does signal end-of-stream (a
non-repeating trace, or a bounded generator): ``"complete_all"`` (default) ends the phase
for every consumer at that first signal; ``"complete_consumer"`` retires only the consumer
whose producer ended and lets the others run on to their own phase lengths (heterogeneous
mixes). Any value other than the exact string ``"complete_consumer"`` is treated as
``"complete_all"``.

The legacy format sets ``repeat`` only when ``-i`` is given; without ``-i`` each trace runs
once, to its end.

Instead of ``warmup_length``/``simulation_length``, a controller may declare an
arbitrary phase list::

    "phases": [
        {"name": "Warmup",      "is_warmup": true,  "length": 10000000},
        {"name": "FastForward", "is_warmup": false, "roi": false, "length": 50000000},
        {"name": "Measured",    "is_warmup": false, "length": 100000000}
    ]

Each entry needs a ``length``, a whole number. ``name`` defaults to ``"Phase"``, ``is_warmup``
to ``false`` and ``roi`` to the opposite of ``is_warmup``; a ``_comment`` is allowed and any
other key is an error.
``"phases"`` cannot be given together with ``warmup_length`` or ``simulation_length``. When
those two are used, one that is left out takes the root-level key of that name, and is 0
without one.

**Multiple controllers.** A configuration may declare any number of phase controllers.
Each governs a set of ``module_lifecycle`` modules, named by reference in
``"governs": ["@cpu0", "@cpu0_L1I", "@cpu0_L1D"]``, so different completion and health
policies can apply to different parts of a heterogeneous system. A controller with no
``"governs"`` governs every ``module_lifecycle`` module declared before it, so it is
declared after them. The governed sets must be
disjoint and together cover every ``module_lifecycle`` module — so each module hears phase
edges from exactly one controller and its statistics are attributed unambiguously — which
the environment validates at startup. Each set must include at least one packet consumer:
a phase ends when its consumers have made their progress, so ``PHASE_CONTROLLER`` stops
with an error when it governs none. Each controller owns its own phase plan and drives it
independently: the run aborts if *any* controller aborts and ends once *every* controller is
DONE.

The legacy environment always creates one ``PHASE_CONTROLLER`` whose phases are defined by
the ``-w``/``-i`` CLI options. An explicit configuration must declare at least one
controller; a run without one is an error.

------------------------------------------
Hooks and Listeners
------------------------------------------

A **listener** watches a run and reports on it without being part of it. Performance
characterisation lives here: anything that wants to observe what the simulator is doing --
count events, trace behaviour, print progress -- is a listener, and none of it requires
touching the models being measured.

Listeners observe **hooks**: named points the simulator reports from. The hooks it emits are

.. list-table::
   :header-rows: 1
   :widths: 20 80

   * - Hook
     - Reported when
   * - ``progress``
     - A consumer advanced, or ran the first cycle of a phase. Carries the consumer, and its
       cumulative progress and cycles, in that consumer's own unit.
   * - ``phase_begin``
     - A phase controller began a phase on the modules it governs. Carries the ``phase_info``
       and the consumers among those modules.

Using listeners
^^^^^^^^^^^^^^^^^^^^

A listener is an ordinary module: you get one because a configuration asks for one, and a run
that asks for nothing observes nothing. Declare it alongside the caches and cores::

    {"name": "heartbeat", "module": "listener", "model": "HEARTBEAT", "frequency": 1000000}

Give a parameter a ``$var`` and it becomes a command-line option, so a listener's settings can
change per run without editing the configuration::

    {"name": "heartbeat", "module": "listener", "model": "HEARTBEAT", "frequency": "$hb_freq"}

then ``--hb_freq 1000000``. A ``$var`` that is not given on the command line takes the value of
the root-level configuration key of the same name (so ``"hb_freq": 1000000`` at the root is its
default), else the entry of that name in the root ``"globals"``; such a value may itself be a
``$var``. With none of these, the run stops with an error naming the variable. There is no
separate switch for choosing listeners; declaring them is how you choose them.

A ``$var`` may stand for any string value in an explicit configuration, including a module's
``"model"``, a phase's ``"length"`` and the string inside a typed value: ``{"time": "$cp"}`` with ``--cp 200p``. The
typed wrapper stays in the configuration; ``"clock_period": "$cp"`` is not read as a time. A
variable named like an existing option (``$json``, ``$config``) is an error, and ``--help``
does not list the options that variables create.

Four variables are built in and create no option:

* ``$traceN`` is the trace at position N on the command line, counting from 0.
* ``$cloudsuite`` is ``true`` when ``-c`` is given and ``false`` otherwise. ``-c`` does nothing
  in a configuration that does not read ``$cloudsuite``.
* ``$simulation_instructions`` is the value of ``-i``. Without ``-i`` the run stops with an
  error.
* ``$warmup_instructions`` is the value of ``-w``. Without ``-w`` it is a fifth of ``-i``, or 0
  when ``-i`` is not given either.

The legacy configuration format has no place to declare one, so it builds a ``HEARTBEAT`` of
its own — the classic ChampSim behaviour, where every run prints progress. Its interval comes
from the root-level ``"heartbeat_frequency"``, and ``--hide-heartbeat`` (or ``"hide_heartbeat":
true``) omits it.

The shipped ``HEARTBEAT`` prints the periodic
``Heartbeat CPU N instructions: ... cumulative IPC: ...`` line.

Writing a listener
^^^^^^^^^^^^^^^^^^^^

Subscribe to the hooks you care about and keep the handles. Parameters come from the
configuration, so a study's knobs can change without recompiling:

.. code-block:: cpp

    #include <cstdint>

    #include "hooks.h"
    #include "modules.h"

    class miss_counter : public champsim::modules::listener
    {
      uint64_t threshold_;
      champsim::subscription sub_;

    public:
      explicit miss_counter(champsim::modules::ModuleBuilder builder)
        : threshold_(builder.get_parameter<uint64_t>("threshold", true, 1000)),
          sub_(champsim::hooks::progress.subscribe(
              [this](const champsim::modules::packet_consumer& /*consumer*/, const uint64_t& /*progress*/, const uint64_t& /*cycles*/) {
                // ... observe ...
              }))
      {}
    };
    static champsim::modules::listener::register_module<miss_counter> reg("MISS_COUNTER");

Put the implementation in ``src/listeners/``; it is compiled in from there. Keep the
``champsim::subscription`` a member -- dropping it unsubscribes, so a listener that discards
its handles is never called.

To report something new, declare a hook next to whatever reports it and emit it. No central
file lists them, so a study can add its own without modifying the framework:

.. code-block:: cpp

    // in your own header
    namespace champsim::hooks {
    inline champsim::hook<void(const champsim::address&, bool)> my_event{"my_event"};
    }

    // wherever the event happens
    champsim::hooks::my_event.emit(addr, hit);

A hook nobody is listening to costs a load and a branch, so one may sit in a hot path and you do
not need to guard it -- ``emit`` is already the fast path. If building the payload is itself
expensive, ``listening()`` lets you skip that too::

    if (champsim::hooks::my_event.listening()) {
      champsim::hooks::my_event.emit(addr, expensive_to_compute());
    }

A listener that needs phase edges, or that wants to publish its own statistics into a phase's
results, may also inherit ``champsim::module_lifecycle`` -- it is then a phase participant and
must be governed by a phase controller like any other.

------------------------------------------
Idle Cycle Skipping
------------------------------------------

Operables may skip cycles in which they have no work. The hook:

.. code-block:: cpp

    class operable {
      // Called before each local cycle is simulated, with current_time already
      // advanced to the cycle under consideration.
      //   return 0 -> simulate this cycle (operate() runs)
      //   return n -> skip n local cycles without simulation
      virtual long poll_cycle() { return 0; }
    };

A skipped cycle advances ``current_time`` and contributes no progress — exactly like an
idle ``operate()`` — so observable behavior is unchanged. Implementations must uphold
two rules:

* **Parent-ticked hooks continue.** Any submodule hook that is contractually per-cycle
  must still fire on skipped cycles. The cache's ``poll_cycle`` calls
  ``prefetcher_cycle_operate`` (and keeps its upper-level round-robin aligned) while
  skipping, so prefetcher-internal clocks observe an unbroken cycle stream.
* **Push-fed operables skip at most one cycle at a time.** A module that can receive work
  by external push (channel enqueue, returned-queue push) cannot know that nothing will
  arrive; sleeping further would add latency. Returns greater than 1 are reserved for
  self-contained modules with no external inputs.

The shipped cache, memory controller and page-table walker implement the hook; the core
does not. Skipping is enabled by default; the root config key ``"cycle_skip": false``
disables it globally, which is the switch used to A/B-verify that skipping does not change
results.

Liveness is judged purely by progress: the deadlock detector counts consecutive cycles in
which every ``operate()`` returned zero. **Timer-scheduled** work that retires nothing but
is genuinely advancing — a DRAM refresh in flight, a busy bank — must therefore report a
non-zero progress from its ``operate()`` so those cycles do not count as a stall. Work that
merely waits on another module's response reports zero, which is exactly the state the
deadlock detector exists to catch.

.. _Orch_Discovery:

------------------------------------------
Discovery: Views and Enrollment
------------------------------------------

The environment exposes every constructed module through ``view(interface_name)`` /
``typed_view<T>(interface_name)``. Four aggregate keys cut across interfaces:

* ``"operable"`` — every instance that inherits ``champsim::operable``, whether the
  *interface* or only the *model* inherits it. Anything in this view is ticked
  automatically by the orchestrator.
* ``"module_lifecycle"`` — every instance that inherits ``champsim::module_lifecycle``.
* ``"packet_consumer"`` — every instance that inherits ``packet_consumer``.
* ``"packet_producer"`` — every instance that inherits ``packet_producer``.

Submodule-created instances participate: when a parent constructs its children (a core
its producers, a cache its prefetchers), each instance self-enrolls with the environment,
appended after the top-level modules. An operable packet producer nested under a consumer
is therefore found and ticked with no additional wiring. ``get_num(name)`` always agrees
with ``view(name).size()``.

Modules opt into further orchestration roles by inheriting mixins:

* ``champsim::module_lifecycle`` — a module that resets each phase and reports what that
  phase measured. Implement two hooks:

  .. code-block:: cpp

      virtual void begin_phase(bool warmup) {}               // start counting again
      virtual void end_phase(champsim::stat_report& out) {}  // write what this phase measured

  Whatever drives the phases enters one through ``_begin_phase(warmup)``, which records the
  flag and then runs your ``begin_phase`` hook, much as ``_operate()`` wraps ``operate()``. A
  module reads the flag with ``is_warmup()`` and cannot set it.

  ``end_phase`` is called more than once in a phase: each time a governed consumer finishes
  the phase, and once more when the phase ends. Reset your counters in ``begin_phase``, never
  in ``end_phase``.

  Write plaintext lines and JSON into the same report (``champsim::stat_report``, in
  ``inc/stat_report.h``):

  * ``out.line(text)`` appends one plaintext line.
  * ``out.json()`` returns a builder that writes into the report's JSON object. On the
    builder, ``add(name, value)`` sets a named value, ``push_back(name, value)`` appends to
    a named array, and ``group(name)`` returns a builder for a nested object.

  Whatever you write appears in that
  phase's results, keyed by your module's interface, model and name. Write nothing and your
  module simply has no statistics. ``operable`` already inherits this, so a cache or a core
  need only override the hooks; a module that is not operable may inherit it directly. Each
  one must be governed by exactly one phase controller.

------------------------------------------
Root Configuration Key Reference
------------------------------------------

``environment``
    Environment model: ``"LEGACY_ENVIRONMENT"`` (default; classic config format) or
    ``"ENVIRONMENT"`` (explicit format).
``cycle_skip``
    Enable idle cycle skipping (default ``true``).
``heartbeat_frequency``
    Interval, in each consumer's own progress unit, for the heartbeat the legacy format builds
    and for an explicit ``HEARTBEAT`` that is given no ``frequency`` (default ``10000000``).
``hide_heartbeat``
    Omit the heartbeat the legacy format would otherwise build (what ``--hide-heartbeat`` sets).
``block_size``, ``page_size``
    System-wide geometry, published to all modules via the builder globals.
``num_consumers``, ``num_producer_groups``
    Explicit format only. Replace the number of consumers and the number of producer ids that
    the environment counts and publishes to all modules under these names.

Any other non-reserved top-level scalar is likewise published as a global; see
:doc:`Explicit-configuration-format` for globals and lexical scoping.
