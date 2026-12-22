# eXtensible Event Providers

XEP publishes native event sources through `V:/dev/event/<provider>`.
A mount alias such as `U:/dev` exposes the same providers when configured.
The `event` directory lists active registrations. Only the kernel registers
providers. An open uses the existing XFS `DEVDRV` and owns a subscription
for the lifetime of that open file description.

## Provider contract

The versioned `XEP_OPS` table in `fs/xep.h` is a kernel source interface for
built-in providers. An input source reports authoritative state to a provider.
For example, the BIOS keyboard path and CUIS focus changes publish keyboard
snapshots through the `kbd` provider. They share its queue and descriptor
implementation. There is one public provider per event stream.

- Register immutable operations and a unique lowercase name with
  `xep_register`. The registry publishes the corresponding node, and the
  registration owns one reference. Lookup, directory iteration and cookie
  duplication each retain the exact instance. `xep_unregister` consumes the
  registration and removes the name. Existing opens drain their records and
  reach hangup. Outstanding cookies keep the instance alive without retaining
  its name. Reusing the name creates a new directory identity. Operations and
  names have static storage and unregister is a controller operation.
- XEP calls the optional `may_open` predicate before checking the quota and
  again after allocating storage, immediately before binding. The predicate
  runs with IRQs masked and has no side effects. XEP also checks that a
  process-private subscriber still has a live PROCESS at that point. `bind`
  initializes provider-owned state and can enqueue an initial record. It can
  perform additional admission checks and unwinds its own state on failure.
  `unbind` releases provider-side state at final close. A provider can retire
  a subscription early with `xep_retire`, for example when its CUIS session
  ends. With `XEP_PROCESS_PRIVATE`, descriptors stay with the opening process,
  including through duplicates, and XFS excludes them from fork and exec
  inheritance. A provider can also request one reader thread per subscription.
- `xep_deliver` accepts one complete record for an exact live subscription.
  `xep_publish` visits the provider's authorized subscriptions and applies its
  optional filter. It attempts all eligible deliveries and returns the first
  error. A caller that needs to keep non-droppable work pending uses exact
  delivery and handles refusal on its own authoritative state. The provider
  owns routing and must authorize any recipient of exact delivery.
- `read_size` gives the byte count visible to userspace. A provider may keep
  extra internal state in each queue slot and commit a side effect through
  `consumed` after successful copyout. XEP has no public record envelope, mask
  or byte order. Each provider documents its own record and Fcntl ABI.
- A bounded queue can refuse further records with `EAGAIN` and leave existing
  records intact. With `XEP_OVERFLOW_RESET`, XEP discards the backlog and
  reports `POLLERR` until the reader acknowledges `EOVERFLOW`. The provider's
  `recover` callback can enqueue a fresh snapshot sequence atomically.
  A read that has already copied records returns those bytes before the error.
- Provider controls use checked payloads via the XFS sized Fcntl interface.
  `F_SETFL` and readiness use the ordinary descriptor APIs. Reads consume whole
  records after successful checked copyout. Blocking reads wait through the
  cooperative scheduler and return as soon as they run out of available records.
  `Fpoll_time64` checks readiness without consuming records. XFS pins the OFD
  across a pending read, including the scheduler's checks of its readiness
  predicate. A cancelled wait returns through XEP to release its reader claim,
  then through XFS to drop the OFD pin before GEMDOS delivers cancellation.
  The OFD owns the provider cookie through final close. The cookie holds the
  retired instance even if a different provider has registered the same name.

Registry and descriptor state use the kernel's single-CPU interrupt exclusion.
Producers that call delivery, visit subscriptions or retire one hold the same
exclusion across their authoritative state change. Provider callbacks for bind,
close, copyout commit and control execution run with IRQs masked and may neither
sleep nor allocate. `ioctl_spec` describes payload layout without changing
state and can run outside that exclusion, as can the optional pre-wait hook.
The idle hook is entered masked and returns masked, using the existing IRQ
wait path for x32, ARMv7 or m68k.
XEP allocates storage when an OFD opens and charges it to that provider before
allocation. The bounded registry permits 16 live or retained instances, and
there are caps of 64 subscriptions, 128 KiB per instance and 8 KiB per
subscription. Publication allocates nothing and retains no external record
pointer. Providers with subscribers already admitted retain their own storage
regardless of traffic in another queue.

## Keyboard provider

`KBD_PATH` names `V:/dev/event/kbd`. CUIS owns focus, physical key exclusion,
shortcut authorization and the order of ordinary and global notices. XEP owns
its per-open 32-record queue. A queue slot contains the 32-byte `KBD_STATE`
and an internal Caps Lock sample. XEP exposes only the state record. The
keyboard provider updates the Caps Lock sideband after ordinary copyout and
rebuilds the four recovery records in the documented order after overflow.
See [Keyboard input](keyboard.md) for the complete public protocol.
