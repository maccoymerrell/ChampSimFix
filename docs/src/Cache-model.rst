.. _Cache_model:

=====================================
Cache Model
=====================================

The cache model in ChampSim is split into an **interface** and a **default implementation**:

* ``champsim::modules::cache_module`` is the abstract interface that defines the contract
  all cache implementations must fulfill. Prefetchers and replacement policies interact
  with their parent cache through this interface (e.g. ``get_mshr_occupancy_ratio()``,
  ``get_mshr_size()``, ``is_virtual_prefetch()``).

* ``CACHE`` is the default implementation of ``cache_module`` (registered as
  ``"DEFAULT_CACHE"``). It provides the standard set-associative cache model with
  configurable sets, ways, latencies, and queue sizes.

--------------------------------------
Configuration Parameters
--------------------------------------

These parameters can be set in the JSON configuration file (see
:ref:`Explicit_Config` or :ref:`Creating_Config`):

``num_sets``
    Number of cache sets.

``num_ways``
    Number of ways per set.

``mshr_size``
    Capacity of the miss status holding register (MSHR).

``pq_size``
    Prefetch queue capacity.

``hit_latency``
    Latency (in cycles) for a cache hit.

``fill_latency``
    Latency (in cycles) for a cache fill.

``offset_bits``
    Block offset bits (typed as ``{"bits": "6"}``).

``max_tag_bandwidth``
    Maximum tag lookups per cycle.

``max_fill_bandwidth``
    Maximum fills per cycle.

``prefetch_as_load``
    If ``true``, prefetch requests are treated as demand loads.

``match_offset_bits``
    If ``true``, a write that misses is fetched from the lower level like a read, and the
    addresses handed to the prefetchers and the replacement policy keep their offset bits.
    If ``false``, such a write is written without being fetched, and those bits are zero.

``virtual_prefetch``
    If ``true``, prefetcher operates on virtual addresses.

``pref_activate_mask``
    List of access types (e.g. ``["LOAD", "PREFETCH"]``) that trigger the prefetcher.

--------------------------------------
Submodules
--------------------------------------

Each ``CACHE`` instance has two submodules attached through its ``"children"`` array:

* A **prefetcher** (``"module": "prefetcher"``), e.g. ``ip_stride``, ``next_line``, ``no``.
* A **replacement policy** (``"module": "replacement"``), e.g. ``lru``, ``srrip``, ``drrip``.

--------------------------------------
Internal Queues and Buffers
--------------------------------------

``MSHR``
    Miss Status Holding Register — tracks outstanding misses. Sized by ``mshr_size``.

``inflight_fills``
    Fills currently being written into the cache from the lower level.

Each cache also has request queues (RQ), write queues (WQ), and prefetch queues (PQ)
on its upper-level channels.

--------------------------------------
Key Public Methods
--------------------------------------

Lifecycle hooks
^^^^^^^^^^^^^^^^

``initialize()``, ``begin_phase(bool warmup)``, ``end_phase(stat_report&)``, ``end_simulation()``
    Called by the simulation framework at appropriate lifecycle points. ``end_phase`` writes the
    phase's statistics into the report it is given.

``operate()``
    Main per-cycle function. Processes tag lookups, fills, and prefetches each cycle.

Prefetcher interface
^^^^^^^^^^^^^^^^^^^^^^^

``prefetch_line(addr, fill_this_level, metadata)``
    Issue a prefetch request. Called from within a prefetcher module.

``invalidate_entry(addr, scope)``
    Invalidate every cache line at the given address. ``scope`` is an optional ``champsim::origin``: when it names
    an address space, only that address space's lines are invalidated. A line held by physical address belongs to
    no address space and is always invalidated.

Status queries
^^^^^^^^^^^^^^^^

``get_mshr_occupancy()`` / ``get_mshr_size()`` / ``get_mshr_occupancy_ratio()``
    Query MSHR utilization.

``get_rq_occupancy()`` / ``get_wq_occupancy()`` / ``get_pq_occupancy()``
    Query request, write, and prefetch queue occupancies.

``num_sets()`` / ``num_ways()`` / ``get_offset_bits()``
    Cache geometry accessors.

``is_virtual_prefetch()``
    Whether the prefetcher operates on virtual addresses.

Statistics
^^^^^^^^^^^^

``get_sim_stats()``
    Return the current phase's performance counters.

--------------------------------------
Module Interface Hooks
--------------------------------------

The ``CACHE`` class delegates to its submodules through these internal hooks:

**Prefetcher hooks:**
    ``impl_prefetcher_initialize()``, ``impl_prefetcher_cache_operate()``,
    ``impl_prefetcher_cache_fill()``, ``impl_prefetcher_cycle_operate()``,
    ``impl_prefetcher_final_stats()``, ``impl_prefetcher_branch_operate()``

**Replacement hooks:**
    ``impl_initialize_replacement()``, ``impl_find_victim()``,
    ``impl_update_replacement_state()``, ``impl_replacement_cache_fill()``,
    ``impl_replacement_final_stats()``

