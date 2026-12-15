#include "desktop_drop.hpp"
#include <gtk/gtk.h>

namespace desktop {
namespace {
GtkWidget *panel=nullptr;
Receiver receiver;
Paths payload;
bool initialized=false;
// Use a separate, invisible Xdnd source. Slint already owns the pointer grab,
// so a second gtk_drag_begin() grab would fail while the button is down.
GtkWidget *source=nullptr;
GdkDragContext *drag=nullptr;
GdkDevice *pointer=nullptr;
unsigned button=0;
gint64 expires=0;
Paths outgoing;

void finish_drag() {
    if (drag) g_object_unref(drag);
    drag=nullptr;
    if (source) gtk_widget_destroy(source);
    source=nullptr;
    outgoing.clear();
    expires=0;
}
unsigned held() {
    GdkModifierType state{};
    gdk_window_get_device_position(gdk_get_default_root_window(),pointer,nullptr,nullptr,&state);
    return state & (GDK_BUTTON1_MASK|GDK_BUTTON3_MASK);
}
void update_drag() {
    if (!drag) return;
    if (expires) {
        if (g_get_monotonic_time()>=expires) finish_drag();
        return;
    }
    if (!(held()&button)) {
        if (gdk_drag_context_get_selected_action(drag)==GDK_ACTION_COPY) {
            gdk_drag_drop(drag,GDK_CURRENT_TIME);
            expires=g_get_monotonic_time()+30*G_TIME_SPAN_SECOND;
        } else {
            gdk_drag_abort(drag,GDK_CURRENT_TIME);
            finish_drag();
        }
        return;
    }
    int x=0,y=0;
    GdkScreen *screen=nullptr;
    gdk_device_get_position(pointer,&screen,&x,&y);
    GdkWindow *dest=nullptr;
    GdkDragProtocol protocol=GDK_DRAG_PROTO_NONE;
    gdk_drag_find_window_for_screen(drag,nullptr,screen,x,y,&dest,&protocol);
    gdk_drag_motion(drag,dest,protocol,x,y,GDK_ACTION_COPY,GDK_ACTION_COPY,GDK_CURRENT_TIME);
    if (dest) g_object_unref(dest);
}

void receive(GtkWidget *,GdkDragContext *ctx,gint,gint,GtkSelectionData *data,guint,guint time,gpointer) {
    auto uris=gtk_selection_data_get_uris(data);
    Paths files;
    for (auto it=uris; it && *it; ++it) {
        gchar *host=nullptr;
        gchar *path=g_filename_from_uri(*it,&host,nullptr);
        if (path && (!host || !*host || g_str_equal(host,"localhost"))) files.emplace_back(path);
        g_free(host);
        g_free(path);
    }
    g_strfreev(uris);
    gtk_drag_finish(ctx,!files.empty(),FALSE,time);
    if (!files.empty() && receiver) receiver(std::move(files));
}
void send(GtkWidget *,GdkDragContext *,GtkSelectionData *data,guint,guint,gpointer direct) {
    std::vector<gchar*> uris;
    for (const auto &p:(direct?outgoing:payload))
        if (auto uri=g_filename_to_uri(p.c_str(),nullptr,nullptr)) uris.push_back(uri);
    uris.push_back(nullptr);
    gtk_selection_data_set_uris(data,uris.data());
    for (auto uri:uris) g_free(uri);
}
}
void capture_drag() {
    button=0;
    if (!initialized && !gtk_init_check(nullptr,nullptr)) return;
    initialized=true;
    auto display=gdk_display_get_default();
    if (!g_str_equal(G_OBJECT_TYPE_NAME(display),"GdkX11Display")) return;
    pointer=gdk_seat_get_pointer(gdk_display_get_default_seat(display));
    if (pointer) button=held();
}
bool start_drag(const Paths &files) {
    if (!button || !(held()&button) || files.empty()) return false;
    finish_drag();
    source=gtk_invisible_new();
    gtk_widget_realize(source);
    auto uri=gdk_atom_intern_static_string("text/uri-list");
    auto selection=gdk_atom_intern_static_string("XdndSelection");
    gtk_selection_add_target(source,selection,uri,0);
    g_signal_connect(source,"selection-get",G_CALLBACK(+[](GtkWidget *widget,GtkSelectionData *data,
        guint info,guint time,gpointer) {send(widget,nullptr,data,info,time,widget);}),nullptr);
    auto types=g_list_append(nullptr,uri);
    drag=gdk_drag_begin_for_device(gtk_widget_get_window(source),pointer,types);
    g_list_free(types);
    if (!drag || !gtk_selection_owner_set(source,selection,GDK_CURRENT_TIME)) {
        finish_drag();
        return false;
    }
    outgoing=files;
    update_drag();
    return drag!=nullptr;
}
void pump() {
    update_drag();
    if (initialized) for (int i=0;i<24 && gtk_events_pending();++i) gtk_main_iteration_do(FALSE);
}
void close() {
    finish_drag();
    if (panel) gtk_widget_destroy(panel);
    panel=nullptr;
    payload.clear();
    receiver={};
}
bool show(const std::string &title,const std::string &message,const Paths &files,Receiver callback) {
    if (!initialized && !gtk_init_check(nullptr,nullptr)) return false;
    initialized=true;
    close();
    payload=files;
    receiver=std::move(callback);
    panel=gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(panel),title.c_str());
    gtk_window_set_default_size(GTK_WINDOW(panel),420,155);
    gtk_window_set_keep_above(GTK_WINDOW(panel),TRUE);
    g_signal_connect(panel,"destroy",G_CALLBACK(+[](GtkWidget *,gpointer){panel=nullptr;}),nullptr);
    auto zone=gtk_event_box_new();
    auto label=gtk_label_new(message.c_str());
    gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
    gtk_label_set_justify(GTK_LABEL(label),GTK_JUSTIFY_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(zone),16);
    gtk_container_add(GTK_CONTAINER(zone),label);
    gtk_container_add(GTK_CONTAINER(panel),zone);
    if (receiver) {
        gtk_drag_dest_set(zone,GTK_DEST_DEFAULT_ALL,nullptr,0,GDK_ACTION_COPY);
        gtk_drag_dest_add_uri_targets(zone);
        g_signal_connect(zone,"drag-data-received",G_CALLBACK(receive),nullptr);
    } else {
        gtk_drag_source_set(zone,GDK_BUTTON1_MASK,nullptr,0,GDK_ACTION_COPY);
        gtk_drag_source_add_uri_targets(zone);
        g_signal_connect(zone,"drag-data-get",G_CALLBACK(send),nullptr);
    }
    gtk_widget_show_all(panel);
    gtk_window_present(GTK_WINDOW(panel));
    return true;
}
}
