/* Exercise a second provider through the same XEP core as the keyboard. */
static XEP_PROVIDER *retire_before_wait;
static BOOL probe_revoked;

static BOOL probe_may_open(void) { return run == &first && !probe_revoked; }

static void probe_revoke_access(void) { probe_revoked = TRUE; }

static void probe_before_wait(void)
{
    XEP_PROVIDER *provider = retire_before_wait;

    if (!provider) return;
    retire_before_wait = NULL;
    xep_unregister(provider);
}

static BOOL probe_matches(const XEP_CLIENT *client, const void *record)
{
    const UWORD *filter = xep_context(client);

    return !*filter || *filter == *(const UWORD *)record;
}

static LONG probe_control_spec(UWORD command, XFS_IOCTL_SPEC *spec)
{
    if (command != 1) return EINVFN;
    *spec = (XFS_IOCTL_SPEC){.kind = XFS_IOCTL_IN, .size = sizeof(UWORD)};
    return E_OK;
}

static LONG probe_control(XEP_CLIENT *client, UWORD command, void *data, ULONG bytes)
{
    UWORD *filter = xep_context(client);

    if (command != 1 || bytes != sizeof(*filter)) return EINVFN;
    *filter = *(const UWORD *)data;
    return E_OK;
}

static const XEP_OPS probe_ops = {
    .version = XEP_VERSION, .size = sizeof(XEP_OPS), .name = "probe",
    .read_size = sizeof(UWORD), .record_size = sizeof(UWORD), .capacity = 2,
    .max_clients = 2, .client_size = sizeof(UWORD), .may_open = probe_may_open,
    .matches = probe_matches, .ioctl_spec = probe_control_spec, .ioctl = probe_control,
    .before_wait = probe_before_wait
};

static int xep_checks(void)
{
    FILEPTR a = {.flags = GEMDOS_O_NDELAY}, b = a, keyboard = a, rejected = a;
    XEP_PROVIDER *provider, *lookup, *replacement;
    XFS_IOCTL_SPEC spec;
    ULONG node, before, notifications;
    UWORD value = 7, other = 8, received[2];
    const LONG size = sizeof(UWORD);
    uintptr_t irq;
    unsigned index = 0;
    KBD_STATE keys;
    LONG session;

    run = &first;
    CHECK(xep_register(&probe_ops, &provider) == E_OK);
    CHECK(xep_register(&probe_ops, &replacement) == EACCDN);
    CHECK(xep_lookup("PROBE", &lookup) == E_OK && provider == lookup);
    node = xep_node(provider);
    xep_release(lookup);
    CHECK(xep_next_provider(&index, &lookup) == E_OK && lookup == keyboard_provider);
    xep_release(lookup);
    index++;
    CHECK(xep_next_provider(&index, &lookup) == E_OK && lookup == provider);
    xep_release(lookup);

    irq = kowner_irq_save();
    before = allocations;
    notifications = poll_notifications;
    CHECK(xep_publish(provider, &value) == E_OK && before == allocations && notifications == poll_notifications);
    kowner_irq_restore(irq);
    a.fc.index = b.fc.index = rejected.fc.index = (long)(uintptr_t)provider;
    CHECK(xep_hold(provider) == E_OK);
    allocation_hook = probe_revoke_access;
    CHECK(xep_device.open(&rejected) == EACCDN && !allocation_hook && probe_revoked);
    CHECK(!rejected.devinfo && !xep_first(provider) && !provider->count && allocations == frees);
    xep_release(provider);
    probe_revoked = FALSE;
    CHECK(xep_hold(provider) == E_OK && xep_device.open(&a) == E_OK);
    CHECK(xep_hold(provider) == E_OK && xep_device.open(&b) == E_OK);
    CHECK(xep_device.open(&rejected) == ENHNDL);
    run = &second;
    CHECK(xep_device.open(&rejected) == EACCDN);
    run = &first;
    CHECK(xep_ioctl_spec(&b, 1, &spec) == E_OK && spec.kind == XFS_IOCTL_IN && spec.size == size);
    CHECK(xep_ioctl(&b, 1, &other, size) == E_OK);
    CHECK(xep_read(&a, (uintptr_t)received, 1) == EINVAL);
    CHECK(xep_read(&a, (uintptr_t)received, size) == EAGAIN);

    session = cuis_service(CUIS_SESSION_START,0);
    CHECK(session >= 0 && keyboard_open(&keyboard) == E_OK);
    CHECK(cuis_peer_service(CUIS_PEER_RAISE,session,session,0,0,0) == E_OK);
    while (read_key(&keyboard,&keys) == sizeof(keys)) ;
    irq = kowner_irq_save();
    CHECK(xep_publish(provider, &value) == E_OK && xep_publish(provider, &other) == E_OK);
    CHECK(xep_publish(provider, &value) == EAGAIN);
    kowner_irq_restore(irq);
    CHECK(tap_key(0x1e));
    CHECK(read_key(&keyboard,&keys) == sizeof(keys) && kbd_down(&keys,0x1e));
    CHECK(read_key(&keyboard,&keys) == sizeof(keys) && !kbd_has_keys(&keys));
    CHECK(xep_ready(&a,FS_READY_READ) == FS_READY_READ && xep_ready(&a,0) == 0);
    fail_copy = TRUE;
    CHECK(xep_read(&a,(uintptr_t)received,size) == EIMBA);
    fail_copy = FALSE;
    CHECK(xep_ready(&a,FS_READY_READ) == FS_READY_READ);

    xep_unregister(provider);
    CHECK(xep_lookup("probe", &lookup) == EFILNF && xep_device.open(&rejected) == EUNDEV);
    CHECK(xep_next_provider(&index, &lookup) == ENMFIL);
    CHECK(xep_register(&probe_ops, &replacement) == E_OK && replacement != provider);
    CHECK(xep_node(replacement) != node && xep_lookup("probe", &lookup) == E_OK && lookup == replacement);
    xep_release(lookup);
    irq = kowner_irq_save();
    CHECK(xep_deliver(client_of(&a), &value) == EACCDN);
    CHECK(xep_publish(replacement, &value) == E_OK);
    kowner_irq_restore(irq);
    CHECK(xep_read(&a,(uintptr_t)received,2 * size) == 2 * size && received[0] == value && received[1] == other);
    CHECK(xep_read(&b,(uintptr_t)received,2 * size) == size && received[0] == other);
    CHECK(xep_ready(&a,0) == FS_READY_HANGUP && xep_read(&a,(uintptr_t)received,size) == 0);
    CHECK(xep_ioctl(&a,1,&other,size) == EUNDEV);
    CHECK(xep_device.close(&a,0) == E_OK && xep_device.close(&b,0) == E_OK);
    xep_release(provider);
    xep_release(provider);
    xep_unregister(replacement);
    CHECK(xep_register(&probe_ops, &replacement) == E_OK && replacement == provider);
    CHECK(xep_node(replacement) != node);
    rejected.flags = 0;
    rejected.fc.index = (long)(uintptr_t)replacement;
    CHECK(xep_hold(replacement) == E_OK && xep_device.open(&rejected) == E_OK);
    cancel_on_wait = 1;
    CHECK(xep_read(&rejected,(uintptr_t)received,size) == EACCDN && !cancel_on_wait);
    CHECK(!client_of(&rejected)->reading && input_irqs);
    retire_before_wait = replacement;
    CHECK(xep_read(&rejected,(uintptr_t)received,size) == 0 && !retire_before_wait);
    CHECK(xep_ready(&rejected,0) == FS_READY_HANGUP);
    CHECK(xep_device.close(&rejected,0) == E_OK);
    xep_release(replacement);
    CHECK(xep_device.close(&keyboard,0) == E_OK);
    cuis_process_exit(&first);
    CHECK(allocations == frees);
    return 0;
}
