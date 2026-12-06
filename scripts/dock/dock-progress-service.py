#!/usr/bin/python3
import glob
import json
import os
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

SERVICE_NAME = "org.quickshell.DockProgress"
OBJECT_PATH = "/DockProgress"
INTERFACE_NAME = "org.quickshell.DockProgress"

progress_state = {}
last_emitted_json = ""
held_bus_names = []
sender_comm_cache = {}

KNOWN_TERMINALS = {
    "kitty",
    "alacritty",
    "foot",
    "wezterm",
    "konsole",
    "gnome-terminal-server",
    "ptyxis",
    "xfce4-terminal",
}
KNOWN_SHELLS = {"bash", "zsh", "fish", "sh"}
IGNORED_CMDS = {
    "vim",
    "nvim",
    "nano",
    "emacs",
    "less",
    "more",
    "man",
    "btop",
    "htop",
    "top",
    "nvtop",
    "lazygit",
}


def normalize_app_id(uri_or_name):
    if not uri_or_name:
        return ""
    name = str(uri_or_name).strip()
    if name.startswith("application://"):
        name = name[len("application://") :]
    if name.endswith(".desktop"):
        name = name[: -len(".desktop")]
    return name.lower()


def emit_state():
    global last_emitted_json
    current_json = json.dumps(progress_state)
    if current_json != last_emitted_json:
        last_emitted_json = current_json
        sys.stdout.write(current_json + "\n")
        sys.stdout.flush()


class DockProgressDBusService(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, OBJECT_PATH)

    @dbus.service.method(INTERFACE_NAME, in_signature="sdb", out_signature="")
    def SetProgress(self, app_id, progress, visible):
        key = normalize_app_id(app_id)
        if not key:
            return
        if not visible or progress < -1.0:
            progress_state.pop(key, None)
        else:
            prog = float(progress)
            indeterminate = prog < 0.0
            progress_state[key] = {
                "progress": prog if not indeterminate else -1.0,
                "indeterminate": indeterminate,
            }
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="sb", out_signature="")
    def SetIndeterminate(self, app_id, visible):
        key = normalize_app_id(app_id)
        if not key:
            return
        if not visible:
            progress_state.pop(key, None)
        else:
            progress_state[key] = {"progress": -1.0, "indeterminate": True}
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="s", out_signature="")
    def ClearProgress(self, app_id):
        key = normalize_app_id(app_id)
        if not key:
            return
        progress_state.pop(key, None)
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetState(self):
        return json.dumps(progress_state)


# KDE JobView implementation
kde_jobs = {}
job_counter = 0


class JobView(dbus.service.Object):
    def __init__(self, bus, path, app_id, sender):
        super().__init__(bus, path)
        self.app_id = app_id
        self.sender = sender
        self.path = path
        self.progress = -1.0
        self.indeterminate = True
        self.total_amount = 0
        self.processed_amount = 0

    def update_progress(self, prog, indeterminate):
        self.progress = prog
        self.indeterminate = indeterminate
        progress_state[self.app_id] = {
            "progress": self.progress,
            "indeterminate": self.indeterminate,
        }
        emit_state()

    @dbus.service.method("org.kde.JobViewV2", in_signature="u", out_signature="")
    def setTotalAmount(self, amount):
        self.total_amount = amount
        if self.total_amount > 0 and self.processed_amount > 0:
            p = min(1.0, max(0.0, self.processed_amount / self.total_amount))
            self.update_progress(p, False)

    @dbus.service.method("org.kde.JobViewV2", in_signature="u", out_signature="")
    def setProcessedAmount(self, amount):
        self.processed_amount = amount
        if self.total_amount > 0:
            p = min(1.0, max(0.0, self.processed_amount / self.total_amount))
            self.update_progress(p, False)
        else:
            self.update_progress(-1.0, True)

    @dbus.service.method("org.kde.JobViewV2", in_signature="u", out_signature="")
    def setPercent(self, percent):
        p = min(1.0, max(0.0, percent / 100.0))
        self.update_progress(p, False)

    @dbus.service.method("org.kde.JobViewV2", in_signature="s", out_signature="")
    def setInfoMessage(self, message):
        pass

    @dbus.service.method("org.kde.JobViewV2", in_signature="b", out_signature="")
    def setSuspended(self, suspended):
        pass

    @dbus.service.method("org.kde.JobViewV2", in_signature="s", out_signature="")
    def terminate(self, error_message):
        remove_job(self.path)


class JobViewServer(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/JobViewServer")
        self.bus = bus

    @dbus.service.method(
        "org.kde.JobViewServer",
        in_signature="ssi",
        out_signature="o",
        sender_keyword="sender",
    )
    def requestView(self, app_name, app_icon_name, capabilities, sender=None):
        global job_counter
        job_counter += 1
        path = f"/JobViewServer/Job_{job_counter}"
        app_id = normalize_app_id(app_name) or normalize_app_id(app_icon_name) or "job"

        job = JobView(self.bus, path, app_id, sender)
        kde_jobs[path] = job
        job.update_progress(-1.0, True)
        return dbus.ObjectPath(path)


def remove_job(path):
    job = kde_jobs.pop(path, None)
    if job:
        try:
            job.remove_from_connection()
        except Exception:
            pass
        has_other = any(j.app_id == job.app_id for j in kde_jobs.values())
        if not has_other:
            progress_state.pop(job.app_id, None)
            emit_state()


def get_comm_for_sender(bus, sender):
    if not sender:
        return ""
    if sender in sender_comm_cache:
        return sender_comm_cache[sender]
    try:
        dbus_obj = bus.get_object("org.freedesktop.DBus", "/org/freedesktop/DBus")
        dbus_iface = dbus.Interface(dbus_obj, "org.freedesktop.DBus")
        pid = dbus_iface.GetConnectionUnixProcessID(sender)
        with open(f"/proc/{pid}/comm", "r") as f:
            comm = f.read().strip().lower()
        sender_comm_cache[sender] = comm
        return comm
    except Exception:
        return ""


def on_name_owner_changed(name, old_owner, new_owner):
    if not new_owner:
        sender_comm_cache.pop(old_owner, None)
        to_remove = [path for path, job in kde_jobs.items() if job.sender == old_owner]
        for path in to_remove:
            remove_job(path)


# Unity LauncherEntry Signal Listener
def on_unity_launcher_update(app_uri, properties):
    app_id = normalize_app_id(app_uri)
    if not app_id:
        return

    props = dict(properties)
    progress_visible = bool(props.get("progress-visible", False))
    prog = float(props.get("progress", -1.0))

    if not progress_visible or prog < -1.0:
        progress_state.pop(app_id, None)
    else:
        indeterminate = (prog < 0.0) or (
            prog == 0.0 and bool(props.get("indeterminate", False))
        )
        progress_state[app_id] = {
            "progress": max(0.0, min(1.0, prog)) if not indeterminate else -1.0,
            "indeterminate": indeterminate,
        }
    emit_state()


# GTK Application Busy property listener
def on_gtk_properties_changed(bus, interface, changed, invalidated, sender=None):
    if interface == "org.gtk.Application" and "Busy" in changed:
        comm = get_comm_for_sender(bus, sender)
        if not comm:
            return
        is_busy = bool(changed["Busy"])
        if is_busy:
            progress_state[comm] = {"progress": -1.0, "indeterminate": True}
            progress_state[f"org.gnome.{comm}"] = {
                "progress": -1.0,
                "indeterminate": True,
            }
        else:
            progress_state.pop(comm, None)
            progress_state.pop(f"org.gnome.{comm}", None)
        emit_state()


# Pure Python fast /proc reader without subprocess
def check_terminals():
    proc_tree = {}
    try:
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            try:
                with open(f"/proc/{entry}/stat", "r") as f:
                    content = f.read()
                    lparen = content.find("(")
                    rparen = content.rfind(")")
                    if lparen == -1 or rparen == -1:
                        continue
                    comm = content[lparen + 1 : rparen].lower()
                    rest = content[rparen + 2 :].split()
                    ppid = int(rest[1])
                    proc_tree[int(entry)] = (ppid, comm)
            except Exception:
                pass
    except Exception:
        return set()

    children_by_ppid = {}
    for pid, (ppid, comm) in proc_tree.items():
        children_by_ppid.setdefault(ppid, []).append((pid, comm))

    busy_terminals = set()
    for pid, (ppid, comm) in proc_tree.items():
        if comm in KNOWN_TERMINALS:
            term_children = children_by_ppid.get(pid, [])
            for cpid, ccomm in term_children:
                if ccomm in KNOWN_SHELLS:
                    stack = [cpid]
                    while stack:
                        cur = stack.pop()
                        for scpid, scomm in children_by_ppid.get(cur, []):
                            if scomm not in IGNORED_CMDS and scomm not in KNOWN_SHELLS:
                                busy_terminals.add(comm)
                            stack.append(scpid)
    return busy_terminals


def periodic_system_check(bus):
    changed = False

    # 1. Chrome & Firefox downloads check
    dl_dir = os.path.expanduser("~/Downloads")
    has_chrome_dl = bool(glob.glob(os.path.join(dl_dir, "*.crdownload")))
    if has_chrome_dl:
        if "google-chrome" not in progress_state:
            progress_state["google-chrome"] = {"progress": -1.0, "indeterminate": True}
            changed = True
    elif "google-chrome" in progress_state and progress_state["google-chrome"].get(
        "indeterminate"
    ):
        progress_state.pop("google-chrome", None)
        changed = True

    has_firefox_dl = bool(glob.glob(os.path.join(dl_dir, "*.part")))
    if has_firefox_dl:
        if "firefox" not in progress_state:
            progress_state["firefox"] = {"progress": -1.0, "indeterminate": True}
            changed = True
    elif "firefox" in progress_state and progress_state["firefox"].get("indeterminate"):
        progress_state.pop("firefox", None)
        changed = True

    # 2. Nautilus Busy check
    try:
        nautilus_obj = bus.get_object("org.gnome.Nautilus", "/org/gnome/Nautilus")
        nautilus_props = dbus.Interface(nautilus_obj, "org.freedesktop.DBus.Properties")
        is_busy = bool(nautilus_props.Get("org.gtk.Application", "Busy"))
        if is_busy:
            if "org.gnome.nautilus" not in progress_state:
                progress_state["org.gnome.nautilus"] = {
                    "progress": -1.0,
                    "indeterminate": True,
                }
                progress_state["nautilus"] = {"progress": -1.0, "indeterminate": True}
                changed = True
        else:
            if "org.gnome.nautilus" in progress_state and progress_state[
                "org.gnome.nautilus"
            ].get("indeterminate"):
                progress_state.pop("org.gnome.nautilus", None)
                progress_state.pop("nautilus", None)
                changed = True
    except Exception:
        pass

    # 3. Terminal active command check
    busy_terms = check_terminals()
    for term in KNOWN_TERMINALS:
        if term in busy_terms:
            if term not in progress_state:
                progress_state[term] = {"progress": -1.0, "indeterminate": True}
                changed = True
        elif term in progress_state and progress_state[term].get("indeterminate"):
            progress_state.pop(term, None)
            changed = True

    if changed:
        emit_state()
    return True


def handle_cli(bus, args):
    try:
        remote_obj = bus.get_object(SERVICE_NAME, OBJECT_PATH)
        iface = dbus.Interface(remote_obj, INTERFACE_NAME)
    except Exception as e:
        sys.stderr.write(f"Error connecting to {SERVICE_NAME}: {e}\n")
        sys.exit(1)

    cmd = args[1]
    if cmd == "set" and len(args) >= 4:
        app_id = args[2]
        prog = float(args[3])
        iface.SetProgress(app_id, prog, True)
    elif cmd in ("indeterminate", "loading") and len(args) >= 3:
        app_id = args[2]
        iface.SetIndeterminate(app_id, True)
    elif cmd in ("clear", "reset") and len(args) >= 3:
        app_id = args[2]
        iface.ClearProgress(app_id)
    elif cmd == "dump":
        print(iface.GetState())
    else:
        sys.stderr.write(
            "Usage: dock-progress-service.py [set <appId> <0.0-1.0|-1> | indeterminate <appId> | clear <appId> | dump]\n"
        )
        sys.exit(1)


def main():
    global held_bus_names
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()

    if len(sys.argv) > 1:
        handle_cli(bus, sys.argv)
        return

    # Daemon mode
    try:
        held_bus_names.append(
            dbus.service.BusName(SERVICE_NAME, bus, replace_existing=True)
        )
    except Exception as e:
        sys.stderr.write(f"Warning: could not acquire {SERVICE_NAME}: {e}\n")

    try:
        held_bus_names.append(
            dbus.service.BusName("com.canonical.Unity", bus, do_not_queue=True)
        )
    except Exception:
        pass

    try:
        held_bus_names.append(
            dbus.service.BusName("org.kde.JobViewServer", bus, do_not_queue=True)
        )
        JobViewServer(bus)
    except Exception as e:
        sys.stderr.write(
            f"Notice: org.kde.JobViewServer already in use or unavailable: {e}\n"
        )

    try:
        held_bus_names.append(
            dbus.service.BusName("org.kde.kuiserver", bus, do_not_queue=True)
        )
    except Exception:
        pass

    service_obj = DockProgressDBusService(bus)

    bus.add_signal_receiver(
        on_unity_launcher_update,
        signal_name="Update",
        dbus_interface="com.canonical.Unity.LauncherEntry",
    )

    bus.add_signal_receiver(
        lambda iface, changed, inval, sender=None: on_gtk_properties_changed(
            bus, iface, changed, inval, sender
        ),
        signal_name="PropertiesChanged",
        dbus_interface="org.freedesktop.DBus.Properties",
        sender_keyword="sender",
    )

    bus.add_signal_receiver(
        on_name_owner_changed,
        signal_name="NameOwnerChanged",
        dbus_interface="org.freedesktop.DBus",
    )

    GLib.timeout_add(300, lambda: periodic_system_check(bus))
    emit_state()

    loop = GLib.MainLoop()
    try:
        loop.run()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
