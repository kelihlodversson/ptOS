# ptOS userspace utilities

## netcfg

`NETCFG.TOS` lists Ethernet interfaces and configures static IPv4 and IPv6
through the native XIF controls. A ptOS build with `CONF_WITH_NATIVE_IP=y`
produces `obj/NETCFG.TOS`. The same binary is available through `make netcfg`
and goes on the regression media built by `make test-dir` or `make test-hd`.
Build for the target configuration and copy the executable to its boot drive
or program directory. It links ptLibc statically. ARM, m68k and x32 each need
their own binary.

On virtio-net targets, boot with the trusted entropy provider and a network
device. See [native IP admission and validation](../doc/lwip-core.txt) for
the required kernel options and QEMU setup. A socket readiness error means
the kernel has yet to admit network sockets. Interface configuration applies
to the current boot.

From EmuCON, `netcfg` lists interfaces. `netcfg show vnet0` displays one
interface, including its scope ID, administrative and carrier state, MTU,
addresses, gateway and packet counters. IPv6 status reports whether the
static address is ready after duplicate address detection. The kernel supplies
the link-local address and the scope ID used with it.

Use the name shown by `netcfg` in a `set` command. For example, on a private
test link with gateway `198.51.100.2`:

```text
netcfg set vnet0 up default inet 198.51.100.15/24 gateway 198.51.100.2 inet6 2001:db8:1::f/64
netcfg show vnet0
```

The kernel accepts IPv4 prefixes from `/1` to `/32` and one static IPv6
address with a `/64` prefix per interface. `gateway none` removes the IPv4
gateway. `inet none` clears the IPv4 address, prefix and gateway. `inet6 none`
clears the static IPv6 address. `default` selects the interface as the default
while it is up. `nodefault` withdraws that selection. `down` also withdraws
the selection and leaves the configured addresses available for the next
`up`. Options are applied left to right and the kernel validates the entire
configuration in one operation. Run administrative commands serially when
changing the same interface because the command reads the current state
before it submits the updated configuration.

Ordinary users can inspect interfaces. The kernel requires an effective UID
of zero for `set`. Errors go to stderr and return a nonzero exit status.
