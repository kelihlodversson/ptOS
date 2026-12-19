/* GEM desktop backgrounds stay in application memory and use the AES painter.
 * Copyright (C) 2026 The pTOS development team. GPL version 2 or later. */
#include "desktop.h"
#include "application.h"
#include "app_context.h"
#include "transport.h"
#include "resource_context.h"
#include "layout.h"
#include "gemerror.h"
#include "gemobjtree.h"

static __inline__ AES_DESKTOP_STATE *desktop_state(AESGLOBAL *global)
{
    return &aes_app_context(global)->desktop;
}

typedef struct desktop_region {
    struct desktop_region *next;
    GRECT rect;
} DESKTOP_REGION;
static void free_regions(DESKTOP_REGION **head)
{
    DESKTOP_REGION *item;
    while ((item = *head) != NULL) {
        *head = item->next; (void)aes_resource_discard(item);
    }
}

/* A tree may be shared by the desktop and several windows. Identify the
 * registered subtree by ancestry so other drawing requires its own scope. */
VDI_SURFACE *aes_desktop_target(AESGLOBAL *global, OBJECT *tree, WORD object)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    if (retained->surface && tree == retained->tree && !aes_frames_suspended(global)) {
        while (object != NIL) {
            if (object == retained->root) return retained->surface;
            object = get_par(tree,object);
        }
    }
    return NULL;
}

VDI_SURFACE *aes_desktop_classic_target(AESGLOBAL *global, uint32_t tree, WORD start)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    LONG session = aes_application_session(global);
    VDI_SURFACE *target = NULL;

    if (cuis_call6(CUIS_DISPLAY_LOCK,session,1,1,0,0,0) != E_OK) return NULL;
    if (retained->surface && !aes_frames_suspended(global) &&
        aes_classic_desktop_contains(global,tree,start,retained->root)) {
        target = retained->surface;
        vdi_surface_retain(target);
    }
    (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
    return target;
}

BOOL aes_desktop_detach_surface(AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    if (!retained->surface) return TRUE;
    if (cuis_call6(CUIS_WINDOW_SURFACE,CUIS_REGION_BACKGROUND,CUIS_SURFACE_DETACH,0,0,0,0) != E_OK)
        return FALSE;
    vdi_context_revoke_surface(aes_app_context(global)->graphics.render_context,retained->surface);
    aes_vdi_surface_unmap(retained->surface);
    retained->surface = NULL;
    retained->paint_revision++;
    return TRUE;
}

BOOL aes_desktop_registered(AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    return retained->installed;
}

static void discard_desktop_paint(AES_DESKTOP_STATE *retained)
{
    ULONG mask = aes_redraw_block_signals();

    __atomic_store_n(&retained->paint_ready,FALSE,__ATOMIC_RELEASE);
    aes_vdi_surface_unmap(retained->paint_source);
    retained->paint_source = NULL;
    if (retained->paint_surface != retained->surface)
        aes_vdi_surface_unmap(retained->paint_surface);
    retained->paint_surface = NULL;
    if (retained->paint_retired != retained->surface)
        aes_vdi_surface_unmap(retained->paint_retired);
    retained->paint_retired = NULL;
    if (retained->paint_fd >= 0) aes_vdi_surface_close(retained->paint_fd);
    retained->paint_fd = -1;
    __atomic_store_n(&retained->paint_owner,0,__ATOMIC_RELEASE);
    aes_redraw_restore_signals(mask);
}

static void own_desktop_paint(AES_DESKTOP_STATE *retained)
{
    ULONG tid = aes_redraw_tid();
    __atomic_store_n(&retained->paint_owner,tid ? tid : UINT32_MAX,__ATOMIC_RELEASE);
}

static BOOL desktop_painting(AES_APP_CONTEXT *app)
{
    ULONG owner = __atomic_load_n(&app->desktop.paint_owner,__ATOMIC_ACQUIRE);
    ULONG mask;
    if (!owner || owner == UINT32_MAX || aes_redraw_thread_alive(owner)) return owner != 0;
    mask = aes_redraw_block_signals();
    vdi_context_discard_thread(app->graphics.render_context,owner,false);
    discard_desktop_paint(&app->desktop);
    aes_redraw_restore_signals(mask);
    return FALSE;
}

void aes_desktop_reset(AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    free_regions(&retained->regions);
    if (retained->screen_buffer) (void)aes_resource_discard(retained->screen_buffer);
    retained->screen_buffer = NULL; retained->screen_bytes = 0;
    if (retained->paint_owner) discard_desktop_paint(retained);
    if (retained->surface) aes_vdi_surface_unmap(retained->surface);
    retained->surface = NULL;
    retained->tree = NULL; retained->root = 0; retained->installed = FALSE;
}

/* The compositor clips the opaque desktop against visible surfaces. */
static WORD paint_desktop_tree(OBJECT *tree, WORD root, const GRECT *clip,
                               AESGLOBAL *global, VDI_SURFACE *target)
{
    if (aes_classic_desktop_address(global)) return aes_classic_desktop_draw(global,target,root,clip);
    return aes_objc_draw_surface(tree,root,clip,global,target);
}

BOOL aes_desktop_geometry(GRECT *rect, BOOL work, AESGLOBAL *global)
{
    CUIS_DISPLAY_STATE state;
    LONG top;
    if (aes_application_session(global) < 0 ||
        cuis_call6(CUIS_DISPLAY_INFO,(uintptr_t)&state,0,0,0,0,0) != E_OK) return FALSE;
    top = work ? state.menu_height : 0;
    if (work && !top) {
        WORD wbox, hbox;
        /* GEM reserves its menu strip before the first menu_bar() call.
         * Desktops query this area while placing their initial objects. */
        if (!aes_frame_metrics(&wbox,&hbox,NULL,NULL,global)) return FALSE;
        top = hbox;
    }
    if (state.width <= 0 || state.width > 32767 || state.height <= 0 || state.height > 32767 ||
        top < 0 || top > state.height) return FALSE;
    rect->g_x = 0; rect->g_y = top; rect->g_w = state.width; rect->g_h = state.height-top;
    return TRUE;
}
/* Capture the complete native list before replacing the caller's iterator. */
static BOOL collect_regions(DESKTOP_REGION **head, AESGLOBAL *global)
{
    CUIS_RECT state;
    LONG session = aes_application_session(global), result;
    ULONG index;
    DESKTOP_REGION *item, **tail = head;
    if (session < 0) return FALSE;
    for (index = 0; ; index++) {
        result = cuis_call6(CUIS_REGION_INFO,CUIS_REGION_BACKGROUND,index,(uintptr_t)&state,0,0,0);
        if (!result) return TRUE;
        if (result < 0 || state.x < 0 || state.x > 32767 || state.y < 0 || state.y > 32767 ||
            state.width <= 0 || state.width > 32767 || state.height <= 0 || state.height > 32767 ||
            state.x+state.width > 32767 || state.y+state.height > 32767) return FALSE;
        item = aes_temporary_alloc(sizeof(*item),global);
        if (!item) return FALSE;
        item->next = NULL;
        item->rect.g_x = state.x; item->rect.g_y = state.y;
        item->rect.g_w = state.width; item->rect.g_h = state.height;
        *tail = item; tail = &item->next;
    }
}
WORD aes_desktop_region(BOOL first, GRECT *rect, AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained = desktop_state(global);
    DESKTOP_REGION *snapshot = NULL, *item;
    if (first) {
        BOOL ok;
        if (!mt_wind_update(BEG_UPDATE,global)) return 0;
        ok = collect_regions(&snapshot,global);
        if (!mt_wind_update(END_UPDATE,global)) ok = FALSE;
        if (!ok) { free_regions(&snapshot); return 0; }
        free_regions(&retained->regions); retained->regions = snapshot;
    }
    item = retained->regions;
    if (item) {
        *rect = item->rect; retained->regions = item->next;
        (void)aes_resource_discard(item);
    } else rect->g_x = rect->g_y = rect->g_w = rect->g_h = 0;
    return 1;
}
static LONG publish_desktop(AES_APP_CONTEXT *app, AESGLOBAL *global, LONG session)
{
    AES_DESKTOP_STATE *retained = &app->desktop;
    GRECT current;
    ULONG mask;
    LONG result = cuis_call6(CUIS_DISPLAY_LOCK,session,1,0,0,0,0);

    /* A busy display keeps the finished image for the next dispatch. */
    if (result != E_OK) return result;
    if (!__atomic_load_n(&retained->paint_ready,__ATOMIC_ACQUIRE)) {
        /* A peer settled the completed paint while this thread waited. */
        (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
        return E_OK;
    }
    mask = aes_redraw_block_signals();
    if (aes_frames_suspended(global)) result = EAGAIN;
    else if (retained->started_revision != retained->paint_revision ||
        !aes_desktop_geometry(&current,FALSE,global) ||
        current.g_w != retained->paint_width || current.g_h != retained->paint_height) result = E_CHNG;
    else result = cuis_call6(CUIS_WINDOW_SURFACE,CUIS_REGION_BACKGROUND,retained->paint_fd,0,0,
                             CUIS_SURFACE_BACKGROUND_PAINT,0);
    if (result == EAGAIN) {
        aes_redraw_restore_signals(mask);
        (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
        return result;
    }
    if (result == E_OK) {
        /* Keep the previous mapping in the paint record until retirement. */
        if (retained->surface != retained->paint_surface)
            retained->paint_retired = retained->surface;
        retained->surface = retained->paint_surface;
        retained->surface_width = retained->paint_width;
        retained->surface_height = retained->paint_height;
        vdi_context_revoke_surface(app->graphics.render_context,retained->paint_retired);
    } else (void)cuis_call6(CUIS_BACKGROUND,session,CUIS_BACKGROUND_PAINT_ABORT,0,0,0,0);
    /* Once the ready record is withdrawn there is no publication retry.
     * Settle the kernel claim first, including on a failed publication. */
    own_desktop_paint(retained);
    __atomic_store_n(&retained->paint_ready,FALSE,__ATOMIC_RELEASE);
    if (result == E_OK) retained->paint_surface = NULL;
    aes_redraw_restore_signals(mask);
    (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
    discard_desktop_paint(retained);
#if CONF_WITH_X32_DESKTOP_TEST
    if (result == E_OK) aes_gemdos_call(9,(uintptr_t)"x32 desktop CDIS background mapped\r\n",0,0);
#endif
    /* A different background or display geometry may have become current
     * while painting. Discard its stale candidate and continue the wait. */
    return result == E_CHNG ? E_OK : result;
}

LONG aes_desktop_dispatch(AESGLOBAL *global, BOOL polling)
{
    AES_APP_CONTEXT *app;
    AES_DESKTOP_STATE *retained;
    LONG session = aes_application_session(global), status, result, token;
    ULONG mask, owner;
    OBJECT fallback = { NIL,NIL,NIL,G_BOX,LASTOB,NORMAL,{ 0x00001143L },0,0,0,0 };
    OBJECT *tree;
    GRECT full;
    WORD root;

    if (session < 0) return session;
    app = aes_app_context(global);
    retained = &app->desktop;
    if (!retained->installed || aes_frames_suspended(global)) return E_OK;
    /* A timer poll inside an explicit update can leave the background for
     * the next wait, after the caller has released its outer grant. */
    if (polling && app->windows.update_depth && app->windows.redraw_owner_tid == aes_redraw_tid()) return E_OK;
    if (__atomic_load_n(&retained->paint_ready,__ATOMIC_ACQUIRE)) return publish_desktop(app,global,session);
    status = cuis_call6(CUIS_BACKGROUND,session,2,0,0,0,0);
    if (status < 0) return status;
    if ((status & 3) != 3) {
        /* Successful publication clears dirty status even if its owner
         * exits before retiring the displaced mapping and staged fd. */
        owner = __atomic_load_n(&retained->paint_owner,__ATOMIC_ACQUIRE);
        if (!owner || owner == UINT32_MAX || aes_redraw_thread_alive(owner)) return E_OK;
    }
    result = cuis_call6(CUIS_DISPLAY_LOCK,session,1,0,0,0,0);
    if (result != E_OK) return result;
    aes_claim_redraws(app);
    if (!retained->installed || aes_frames_suspended(global) ||
        __atomic_load_n(&retained->paint_ready,__ATOMIC_ACQUIRE) || desktop_painting(app) ||
        (status & 3) != 3) {
        (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
        return E_OK;
    }
    result = aes_desktop_geometry(&full,FALSE,global) && mt_graf_surface_handle(global) ?
             cuis_call6(CUIS_BACKGROUND,session,CUIS_BACKGROUND_PAINT_BEGIN,0,0,0,0) : EINVFN;
    if (result != E_OK) {
        (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);
        return result == EAGAIN ? E_OK : result;
    }
    mask = aes_redraw_block_signals();
    tree = retained->tree;
    root = retained->root;
    retained->started_revision = retained->paint_revision;
    retained->paint_width = full.g_w;
    retained->paint_height = full.g_h;
    retained->paint_source = retained->surface_width == full.g_w && retained->surface_height == full.g_h ?
                             retained->surface : NULL;
    if (retained->paint_source) vdi_surface_retain(retained->paint_source);
    retained->paint_fd = -1;
    own_desktop_paint(retained);
    aes_redraw_restore_signals(mask);
    (void)cuis_call6(CUIS_DISPLAY_LOCK,session,0,0,0,0,0);

    if (!tree && !aes_classic_desktop_address(global)) {
        fallback.ob_width = full.g_w; fallback.ob_height = full.g_h; tree = &fallback;
    }
    mask = aes_redraw_block_signals();
    result = aes_vdi_surface_stage(full.g_w,full.g_h,&retained->paint_fd,&retained->paint_surface);
    aes_redraw_restore_signals(mask);
    if (result == E_OK) {
        const WORD clip[4] = {0,0,full.g_w-1,full.g_h-1};
        vdi_surface_copy_overlap(retained->paint_surface,retained->paint_source,0,0);
        mask = aes_redraw_block_signals();
        token = vdi_context_begin_paint(app->graphics.render_context,retained->paint_surface,0,0,clip);
        aes_redraw_restore_signals(mask);
        if (token <= 0) result = token;
        else {
            BOOL drawn = paint_desktop_tree(tree,root,&full,global,retained->paint_surface);
            mask = aes_redraw_block_signals();
            result = vdi_context_end(app->graphics.render_context,token);
            aes_redraw_restore_signals(mask);
            if (!drawn || result != E_OK) result = EACCDN;
        }
    }
    if (result != E_OK) {
        (void)cuis_call6(CUIS_BACKGROUND,session,CUIS_BACKGROUND_PAINT_ABORT,0,0,0,0);
        discard_desktop_paint(retained);
        return result;
    }
    __atomic_store_n(&retained->paint_ready,TRUE,__ATOMIC_RELEASE);
    return publish_desktop(app,global,session);
}
/* Consume the prepared classic descriptor even when installation fails. */
static WORD set_desktop(OBJECT *tree, void *classic, WORD root, AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained;
    LONG session = aes_application_session(global), result = EACCDN;
    if (session >= 0) {
        retained = desktop_state(global);
        if (mt_wind_update(BEG_UPDATE,global)) {
            if (!desktop_painting(aes_app_context(global)))
                result = cuis_call6(CUIS_BACKGROUND,session,1,0,0,0,0);
            if (result == E_OK) {
                retained->tree = tree;
                retained->root = tree || classic ? root : ROOT;
                retained->installed = TRUE;
                free_regions(&retained->regions);
                {
                    AES_CLASSIC_TREES *trees = aes_classic_trees(global);
                    void *previous = trees->desktop;
                    trees->desktop = classic;
                    classic = previous;
                }
            }
            if (!mt_wind_update(END_UPDATE,global)) result = EACCDN;
        }
    }
    if (classic) (void)aes_resource_discard(classic);
    return result == E_OK;
}

WORD aes_desktop_set(OBJECT *tree, WORD root, AESGLOBAL *global)
{
    if (aes_application_session(global) < 0 ||
        (tree && (root < 0 || !mt_objc_draw(tree,root,8,0,0,0,0,global)))) return 0;
    return set_desktop(tree,NULL,root,global);
}

WORD aes_desktop_set_classic(void *classic, WORD root, AESGLOBAL *global)
{
    return set_desktop(NULL,classic,root,global);
}

WORD aes_desktop_get(OBJECT **tree, WORD *root, AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained;
    LONG session = aes_application_session(global), status;
    if (session < 0) return 0;
    retained = desktop_state(global);
    status = cuis_call6(CUIS_BACKGROUND,session,2,0,0,0,0);
    if (status < 0 || (retained->installed && !(status & 1))) return 0;
    if (!retained->installed) {
        CUIS_DISPLAY_STATE state;
        if (cuis_call6(CUIS_DISPLAY_INFO,(uintptr_t)&state,0,0,0,0,0) != E_OK ||
            !state.width || !state.height || state.background) return 0;
    }
    if (tree) {
        *tree = retained->tree;
        if (!*tree) *tree = (OBJECT *)(uintptr_t)aes_classic_desktop_address(global);
    }
    if (root) *root = retained->root;
    return 1;
}
void *aes_screen_buffer(LONG *bytes, AESGLOBAL *global)
{
    AES_DESKTOP_STATE *retained;
    LAYOUT_METRICS m;
    LONG size;
    void *replacement;
    if (!aes_layout_metrics(&m,global) || m.wchar <= 0 || m.hchar <= 0 ||
        (LONG)m.wchar*m.hchar > 1024L*1024L/(640*4)) return NULL;
    retained = desktop_state(global);
    /* Native AES reserves 640 character cells for menu/alert saves. This
     * private buffer permits four bytes per pixel, including true colour. */
    size = 640L*m.wchar*m.hchar*4;
    if (size > retained->screen_bytes) {
        replacement = aes_temporary_alloc(size,global);
        if (!replacement) return NULL;
        if (retained->screen_buffer) (void)aes_resource_discard(retained->screen_buffer);
        retained->screen_buffer = replacement; retained->screen_bytes = size;
    }
    *bytes = retained->screen_bytes;
    return retained->screen_buffer;
}
