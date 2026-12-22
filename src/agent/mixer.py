"""GTK Mixer page. All widget and scene mutations run on the main context."""

import math
from pathlib import Path

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
import native
from gi.repository import Gdk, GLib, Gtk, Pango
from monitor import Monitor
from scene import MAX_SYNC_MS, Scenes, check, timing

STATUS = {
    "missing": " · Not connected",
    "several": " · Several found",
    "off": " · Turned off",
    "connecting": " · Connecting",
    "lost": " · Disconnected",
}

monitor = None
engine = None
timer = None


def save():
    """Replaced once the page exists. Called by the window's save prompt."""


def start(window_ptr, page_ptr, band_ptr, outputs_ptr):
    global engine, monitor, timer, save
    window, root, band = [
        gi._gi.pygobject_new_full(p, False) for p in (window_ptr, page_ptr, band_ptr)
    ]
    if root.get_first_child():
        root.remove(root.get_first_child())
    scenes = Scenes(Path(GLib.get_user_config_dir()) / "tuxdroid-capture" / "scenes.json")
    engine = native.Engine(outputs_ptr)

    def is_light():
        return not window.has_css_class("td-theme-dark")

    custom = Gtk.CssProvider()
    custom.load_from_data(b"""
    .td-root button.mute-on { color:var(--td-warning);border-color:var(--td-warning);background:var(--td-surface-alt); }
    .td-root button.more { min-width:24px; padding:0px 2px; }
    .td-root .td-section button.gain { font-feature-settings:"tnum";min-width:64px;padding:0 5px; }
    .td-root .td-section scale slider { min-width:12px; min-height:16px; margin:-6px 0; }
    .td-root.td-compact-layout .td-section .sync-mode > button { padding:0 6px; }
    .td-root .td-section .glyph { color:var(--td-text); }
    .td-root .td-section .meter-number { font-size:0.94rem; min-width:76px; }
    .td-root .td-section .meter-label { font-size:0.84rem; }
    .td-root button.current-scene, .td-root button.current-scene:hover {background:var(--td-accent);color:white;}
    .td-root button.current-scene label {color:white;}
    .td-root button.scene-choice {min-height:32px; padding:0 8px;}
    .td-root button.scene-choice:focus-visible {outline:none;}
    .td-root .td-tabs button:disabled { background-color:var(--td-nav);color:var(--td-text);opacity:1; }
    .td-root .td-tabs button:disabled label { color:var(--td-text);opacity:1; }
    """)
    Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), custom, 620)
    V, H = Gtk.Orientation.VERTICAL, Gtk.Orientation.HORIZONTAL
    C = Gtk.Align.CENTER

    def style(w, classes):
        for c in classes.split():
            w.add_css_class(c)
        return w

    def box(orientation=H, spacing=0, classes=""):
        return style(Gtk.Box(orientation=orientation, spacing=spacing), classes)

    def put(parent, *widgets):
        for w in widgets:
            parent.append(w)

    def grow(w):
        w.set_hexpand(True)
        return w

    def lbl(text, classes="", x=0):
        return style(Gtk.Label(label=text, xalign=x), classes)

    def btn(title, func=None, classes=""):
        b = style(Gtk.Button(label=title, valign=C), classes)
        if func:
            b.connect("clicked", lambda _: func())
        return b

    def panel_title(title, action):
        row = box(H, 8)
        put(row, grow(lbl(title, "td-section-title")), action)
        return row

    def menu(child, tooltip, classes="", *, inset=True):
        b = Gtk.MenuButton(valign=C)
        b.set_child(child)
        b.set_tooltip_text(tooltip)
        style(b.get_first_child(), classes)
        pop = style(Gtk.Popover(), "tuxdroid")

        def apply_theme(*_):
            for name in ("td-theme-light", "td-theme-dark", "td-high-contrast"):
                if window.has_css_class(name):
                    pop.add_css_class(name)
                else:
                    pop.remove_css_class(name)

        pop.connect("show", apply_theme)
        content = box(V, 10, "td-root" if inset else "")
        pop.set_child(content)
        b.set_popover(pop)
        return b, content, pop

    def separator():
        return Gtk.Separator(orientation=H)

    def set_rgb(cr, light, dark):
        rgb = light if is_light() else dark
        cr.set_source_rgb(*[int(rgb[i : i + 2], 16) / 255 for i in [0, 2, 4]])

    def glyph(kind, size=24):
        w = Gtk.DrawingArea(content_width=size, content_height=size, valign=C, halign=C)

        def draw(area, cr, width, height):
            cr.scale(size / 24, size / 24)
            cr.set_line_width(1.65)
            cr.set_line_cap(1)
            cr.set_line_join(1)
            set_rgb(cr, "30343B", "D4DAE0")

            def path(*coords):
                cr.move_to(*coords[0])
                for pt in coords[1:]:
                    cr.line_to(*pt)
                cr.stroke()

            if kind == "mic":
                cr.arc(12, 6, 3.5, math.pi, 2 * math.pi)
                cr.arc(12, 11, 3.5, 0, math.pi)
                cr.close_path()
                cr.stroke()
                cr.arc(12, 11, 7, 0, math.pi)
                cr.stroke()
                path((12, 18), (12, 22))
                path((9, 22), (15, 22))
            elif kind == "piano":
                cr.rectangle(1.5, 4.5, 21, 15)
                cr.stroke()
                cr.set_line_width(1.2)
                for x in [5, 8.5, 12, 15.5, 19]:
                    path((x, 5), (x, 19))
                    if x != 12:
                        cr.rectangle(x - 1.2, 5, 2.4, 8)
                        cr.fill()
            elif kind == "output":
                for x, h in [(2, 3), (7, 6), (12, 10), (17, 5), (22, 2)]:
                    path((x, 12 - h), (x, 12 + h))
            elif kind == "dots":
                for x in [5, 12, 19]:
                    cr.arc(x, 12, 1.7, 0, math.tau)
                    cr.fill()
            elif kind == "add":
                path((12, 4), (12, 20))
                path((4, 12), (20, 12))

        w.set_draw_func(draw)
        return w

    def combined(icon, text):
        row = box(H, 6)
        put(row, glyph(icon, 16), lbl(text))
        return row

    page = box(V, 12, "td-page")
    page.set_vexpand(True)
    toolbar = box(H, 8)
    selection = box(H, 8)
    title = grow(lbl(""))
    title.set_ellipsize(Pango.EllipsizeMode.END)
    put(selection, title, lbl("▾"))
    picker, scene_menu, chooser = menu(selection, "Switch scene · Alt+1 through Alt+9")
    picker.set_size_request(192, -1)
    chooser.set_has_arrow(False)
    chooser.set_offset(0, 3)
    scene_menu.set_spacing(2)
    scene_list = box(V, 2)
    list_scroll = Gtk.ScrolledWindow(
        hscrollbar_policy=Gtk.PolicyType.NEVER,
        propagate_natural_height=True,
        max_content_height=300,
    )
    list_scroll.set_size_request(170, -1)
    list_scroll.set_child(scene_list)
    scene_menu.append(list_scroll)
    actions, commands, cmd_pop = menu(
        glyph("dots", 18), "Rename, duplicate, revert or delete a scene", "more td-flat-action"
    )
    commands.set_spacing(2)
    save_scene = btn("Save", lambda: perform("save"))
    save_scene.set_tooltip_text("Save changes to this scene · Ctrl+S")
    new = btn("", lambda: edit("create"))
    new.set_child(combined("add", "New scene…"))
    for op, label in (
        ("rename", "Rename…"),
        ("duplicate", "Duplicate…"),
        ("revert", "Revert changes"),
        ("delete", "Delete…"),
    ):
        button = btn(label, lambda op=op: edit(op), "td-flat-action")
        button.get_child().set_xalign(0)
        if op == "revert":
            revert_btn = button
        if op == "delete":
            delete_btn = button
        commands.append(button)
    options, opts, pop = menu(lbl("Mix options  ▾"), "Mixer preferences", inset=False)
    limit = Gtk.CheckButton(label="Peak limiter", active=True)
    agent, access, _access_pop = menu(lbl("Agent access  ▾"), "Session permissions", inset=False)

    duck = Gtk.CheckButton(label="Lower other inputs while speaking")
    put(
        opts,
        lbl("Voice priority", "td-section-title"),
        duck,
        separator(),
        btn("Reset levels", lambda: reset_levels()),
    )
    put(toolbar, lbl("Scene"), picker, save_scene, new, actions, grow(box()), agent, options)
    form = box(H, 10, "td-section")
    form.set_visible(False)
    form_title = lbl("", "td-heading")
    entry = Gtk.Entry(max_length=48, placeholder_text="Scene name", hexpand=True)
    copy_mix = Gtk.CheckButton(label="Copy current mix", active=True)
    cancel = btn("Cancel", lambda: form.set_visible(False))
    confirm = btn("Create", lambda: commit(), "suggested-action")
    entry.connect("activate", lambda _: commit())
    put(form, form_title, entry, copy_mix, grow(box()), cancel, confirm)
    scroll = Gtk.ScrolledWindow(vexpand=True, hscrollbar_policy=Gtk.PolicyType.NEVER)
    columns = Gtk.Grid(column_homogeneous=True, column_spacing=12, valign=Gtk.Align.START)
    scroll.set_child(columns)
    left = box(V, 12, "td-section")
    right = box(V, 12, "td-section")
    columns.attach(left, 0, 0, 3, 1)
    output_column = box(V, 10)
    output_column.append(right)
    columns.attach(output_column, 3, 0, 2, 1)
    put(page, toolbar, form, scroll)

    root.append(page)
    notice = lbl("", "td-secondary")
    notice.set_ellipsize(Pango.EllipsizeMode.END)
    page.append(notice)
    notice.hide()
    running = False
    channels = []
    updating = True
    gap = 12

    class Channel:
        def __init__(self, icon, name, desc, initial, value):
            self.name = name
            self.desc = desc
            self.initial = initial
            self.value = value
            self.master = icon == "output"
            self.levels = None
            self.root = box(V, gap)
            row = box(H, 8)
            identity = box(V, 2)
            for text, cls in [(name, "td-heading"), (desc, "td-secondary")]:
                label = lbl(text, cls)
                label.set_ellipsize(Pango.EllipsizeMode.END)
                if text == desc:
                    self.desc_label = label
                label.set_tooltip_text(text)
                identity.append(label)
            self.mute = Gtk.ToggleButton(label="Mute all" if self.master else "Mute", valign=C)
            self.mute.set_tooltip_text("Mute or restore " + name)
            self.mute.connect("toggled", self.on_mute)
            put(row, glyph(icon), grow(identity), self.mute)
            if not self.master:
                more, content, popup = menu(
                    glyph("dots", 17), name + " options", "more td-flat-action"
                )
                self.delay = delay = Gtk.SpinButton.new_with_range(0, 500, 1)
                self.delay.set_increments(1, 10)
                self.delay.set_tooltip_text("Extra delay before mixing, in milliseconds")
                put(
                    content,
                    lbl(name, "td-heading"),
                    panel_title("Input delay (ms)", delay),
                    btn("Reset gain", lambda: (self.scale.set_value(0), popup.popdown())),
                )
                content.append(btn("Remove input", lambda: (popup.popdown(), remove_input(self))))
                row.append(more)
            meters = box(H, 10)
            letters = box(V, 0)
            put(letters, lbl("L", "td-muted meter-label"), lbl("R", "td-muted meter-label"))
            self.meter = Gtk.DrawingArea(content_height=28, valign=C)
            self.meter.set_draw_func(self.paint)
            self.readout = lbl("", "td-numeric td-muted meter-number", 1)
            put(meters, letters, grow(self.meter), self.readout)
            gain = box(H, 12)
            self.scale = Gtk.Scale.new_with_range(H, -36, 12, 0.5)
            self.scale.set_draw_value(False)
            self.scale.set_value(initial)
            self.scale.set_tooltip_text("Adjust gain for " + name)
            self.scale.connect("value-changed", lambda _: self.display())
            self.number = lbl("", "td-numeric", 0.5)
            editor, content, self.popup = menu(self.number, "Set gain in dB", "gain")
            self.editor = Gtk.SpinButton(adjustment=self.scale.get_adjustment(), digits=1)
            put(
                content,
                lbl("Gain (dB)", "td-heading"),
                self.editor,
                btn("Reset to 0 dB", lambda: (self.scale.set_value(0), self.popup.popdown())),
            )
            put(gain, lbl("Gain"), grow(self.scale), editor)
            self.display()
            put(self.root, row, meters, gain)
            channels.append(self)

        def on_mute(self, b):
            if b.get_active():
                b.add_css_class("mute-on")
            else:
                b.remove_css_class("mute-on")
            self.meter.queue_draw()
            b.set_label(
                ("Unmute all" if self.master else "Unmute")
                if b.get_active()
                else ("Mute all" if self.master else "Mute")
            )
            if not updating:
                sync()

        def display(self):
            g = self.scale.get_value()
            self.number.set_text((f"{g:+.1f}" if g else "0.0").replace("-", "−") + " dB")

        def paint(self, area, cr, width, height):
            for i, db in enumerate(self.levels or (-60, -60)):
                y = i * 14 + 3
                muted = not self.master and self.mute.get_active()
                set_rgb(cr, "DCE1E6", "343A40")
                cr.rectangle(0, y, width, 8)
                cr.fill()
                if db <= -60:
                    continue

                def x(d):
                    return round(width * max(0, min(1, (d + 60) / 60)) ** 1.55)

                if muted:
                    # The input is alive, but none of it reaches the mix.
                    set_rgb(cr, "5F656D", "9EA6B0")
                elif db >= 0:
                    set_rgb(cr, "B3261E", "FF7D7D")
                elif db > -5:
                    set_rgb(cr, "8A5700", "F4BD59")
                else:
                    set_rgb(cr, "137333", "6BDF8D")
                cr.rectangle(0, y, x(db), 8)
                cr.fill()
                cr.rectangle(min(width - 2, x(db + 2.5)), y, 2, 8)
                cr.fill()

        def update(self, values):
            if values == self.levels:
                return
            self.levels = values
            self.meter.queue_draw()
            peak = max(self.levels)
            self.readout.set_text(
                "−∞ dBFS" if peak <= -60 else f"{peak:.1f} dBFS".replace("-", "−")
            )

    def sync():
        nonlocal updating
        if not updating:
            native.mute(master.mute.get_active())
        updating = False
        changed()

    def reset_levels():
        for c in channels:
            c.scale.set_value(c.initial)
        pop.popdown()

    def add_input(c):
        choose_pop.popdown()
        c.scale.set_value(0)
        c.delay.set_value(0)
        c.mute.set_active(True)
        c.root.set_visible(True)
        arrange()
        changed()

    def remove_input(c):
        c.root.set_visible(False)
        arrange()
        changed()

    add, choices, choose_pop = menu(combined("add", "Add input"), "Add a local source")
    phone = Channel("mic", "Phone microphone", "Capture input", 0, -15.8)
    piano = Channel("piano", "Roland Digital Piano", "USB", 0, -6.3)
    extra = Channel("mic", "Laptop microphone", "Built-in", 0, -21.4)
    master = Channel("output", "TuxDroid Microphone", "Virtual output · 48 kHz stereo", 0, 0)
    inputs = {"phone": phone, "roland": piano, "laptop": extra}
    put(left, panel_title("Inputs", add))
    left.set_valign(Gtk.Align.START)
    choices.append(lbl("Available inputs", "td-heading"))
    for c in inputs.values():
        c.row_line = separator()
        put(left, c.row_line, c.root)
        c.add_button = btn(c.name, lambda c=c: add_input(c), "td-flat-action")
        c.add_button.get_child().set_xalign(0)
        choices.append(c.add_button)
    no_inputs = lbl("Add an input to start mixing.", "td-secondary")
    left.append(no_inputs)
    test = btn("Refresh routes", engine.refresh, "td-compact")
    routing = lbl("", "td-secondary")
    routing.set_wrap(True)
    routing.set_max_width_chars(38)
    lim = box(H, 6)
    put(lim, grow(limit), lbl("−1.0 dBFS", "td-secondary"))
    limit.set_tooltip_text("Limit the output peak to −1 dBFS")
    put(right, panel_title("Output", test), separator(), master.root, separator(), lim)
    right.set_valign(Gtk.Align.START)
    right.append(routing)
    routing.hide()

    # A scene owns one relative A/V offset. Individual audio inputs have independent trims.
    av_panel = box(V, 6, "td-section")
    output_column.append(av_panel)
    av_row = box(H, 4)
    mode = box(H, 0, "linked td-source-toggle sync-mode")
    audio_mode = Gtk.ToggleButton(label="Audio", active=True)
    video_mode = Gtk.ToggleButton(label="Video")
    video_mode.set_group(audio_mode)
    audio_mode.set_tooltip_text("Delay the whole mix if sound arrives first.")
    video_mode.set_tooltip_text("Delay the picture if you see movement first.")
    put(mode, audio_mode, video_mode)
    amount = Gtk.SpinButton.new_with_range(0, MAX_SYNC_MS, 1)
    amount.set_increments(1, 10)
    amount.set_tooltip_text("Delay in milliseconds · Page Up or Page Down adjusts by 10 ms")
    amount.set_width_chars(4)
    amount.set_max_width_chars(4)
    amount.set_numeric(True)
    reset = btn("Reset", lambda: amount.set_value(0), "td-compact")
    reset.set_tooltip_text("Clear the output offset and keep individual input delays.")
    put(av_row, lbl("Delay"), mode, grow(box()), amount, lbl("ms", "td-muted"))
    details = Gtk.Expander(label="Timing details")
    detail_body = box(V, 8)
    detail_body.set_margin_top(8)
    details.set_child(detail_body)
    summary = lbl("", "td-secondary")
    put(av_panel, panel_title("A/V sync", reset), av_row, details)
    delay_rows = {}
    for key, label in [
        ("video", "Camera"),
        ("phone", "Phone mic"),
        ("roland", "Roland"),
        ("laptop", "Laptop mic"),
    ]:
        row = box(H, 8)
        text = lbl(label)
        text.set_size_request(80, -1)
        graph = grow(Gtk.DrawingArea(content_height=12, valign=C))
        duration = lbl("", "td-numeric", 1)
        duration.set_size_request(62, -1)
        put(row, text, graph, duration)
        detail_body.append(row)
        delay_rows[key] = (row, graph, duration)
    detail_body.append(summary)

    def sync_value():
        return amount.get_value_as_int() * (-1 if video_mode.get_active() else 1)

    def show_timing(state):
        info = timing(state)
        reset.set_sensitive(info["av_sync_ms"] != 0)
        values = {"video": info["video_delay_ms"]}
        for key, data in info["inputs"].items():
            values[key] = data["total_audio_delay_ms"]
        ceiling = max(100, math.ceil(max(values.values()) / 50) * 50)

        def draw(area, cr, width, height, value, is_video):
            set_rgb(cr, "DCE1E6", "343A40")
            cr.rectangle(0, 3, width, 6)
            cr.fill()
            if is_video:
                set_rgb(cr, "005FB8", "73B7FF")
            else:
                set_rgb(cr, "137333", "6BDF8D")
            end = round((width - 2) * value / ceiling)
            cr.rectangle(0, 3, end, 6)
            cr.rectangle(end, 1, 2, 10)
            cr.fill()

        for k, (row, graph, duration) in delay_rows.items():
            row.set_visible(k in values)
            if k not in values:
                continue
            duration.set_text(f"{values[k]} ms")
            graph.set_draw_func(draw, values[k], k == "video")
            if k != "video":
                trim = info["inputs"][k]["delay_ms"]
                desc = inputs[k].desc + (f" · +{trim} ms" if trim else "")
                inputs[k].desc_label.set_text(desc)
                inputs[k].desc_label.set_tooltip_text(desc)
                row.set_tooltip_text(
                    f"Audio delay {info['audio_delay_ms']} ms + input delay {trim} ms"
                )
        summary.set_text("Delays shown exclude device latency.")

    def timing_changed(widget):
        if not updating and (widget is amount or widget.get_active()):
            changed()

    for button in (audio_mode, video_mode):
        button.connect("toggled", timing_changed)
    amount.connect("value-changed", timing_changed)

    def arrange():
        for c in inputs.values():
            visible = c.root.get_visible()
            c.row_line.set_visible(visible)
            c.add_button.set_visible(not visible)
        add.set_sensitive(any(c.add_button.get_visible() for c in inputs.values()))
        no_inputs.set_visible(not any(c.root.get_visible() for c in inputs.values()))

    def changed(*_):
        if updating:
            return
        scenes.live[scenes.active] = {
            "inputs": {
                key: {
                    "gain_db": c.scale.get_value(),
                    "muted": c.mute.get_active(),
                    "delay_ms": c.delay.get_value_as_int(),
                }
                for key, c in inputs.items()
                if c.root.get_visible()
            },
            "master_db": master.scale.get_value(),
            "limiter": limit.get_active(),
            "ducking": duck.get_active(),
            "av_sync_ms": sync_value(),
        }
        show_timing(scenes.live[scenes.active])
        engine.configure(scenes.active, scenes.live[scenes.active])
        dirty = scenes.dirty(scenes.active)
        title.set_text(scenes.active + ("  •" if dirty else ""))
        picker.set_tooltip_text(
            scenes.active + (" · Unsaved changes" if dirty else " · Alt+1 through Alt+9")
        )
        native.unsaved(bool(scenes.unsaved()))
        save_scene.set_sensitive(dirty)
        revert_btn.set_sensitive(dirty)
        delete_btn.set_sensitive(len(scenes.saved) > 1)

    def display_scene():
        nonlocal updating
        updating = True
        state = scenes.live[scenes.active]
        for key, c in inputs.items():
            c.root.set_visible(key in state["inputs"])
            if key in state["inputs"]:
                strip = state["inputs"][key]
                c.mute.set_active(strip["muted"])
                c.scale.set_value(strip["gain_db"])
                c.delay.set_value(strip["delay_ms"])
        # Mute all is deliberately independent of every scene.
        master.scale.set_value(state["master_db"])
        limit.set_active(state["limiter"])
        duck.set_active(state["ducking"])
        (video_mode if state["av_sync_ms"] < 0 else audio_mode).set_active(True)
        amount.set_value(abs(state["av_sync_ms"]))
        arrange()
        sync()

    def refresh_menu(*_):
        while scene_list.get_first_child():
            scene_list.remove(scene_list.get_first_child())
        for index, name in enumerate(scenes.saved, 1):
            active = name == scenes.active
            row = box(H, 10)
            text = grow(lbl(name + ("  •" if scenes.dirty(name) else "")))
            text.set_ellipsize(Pango.EllipsizeMode.END)
            put(row, text, lbl(f"Alt+{index}" if index < 10 else "", "td-secondary"))
            b = btn(
                "",
                lambda n=name: perform("recall", n),
                "td-flat-action scene-choice" + (" current-scene" if active else ""),
            )
            b.set_child(row)
            b.set_tooltip_text(name)
            scene_list.append(b)
        list_scroll.set_size_request(max(158, picker.get_width() - 22), -1)

    chooser.connect("show", refresh_menu)

    notice_id = None

    def notify(text, error=False):
        nonlocal notice_id
        if notice_id:
            GLib.source_remove(notice_id)
        notice.show()
        notice.set_text(text)
        notice.set_tooltip_text(text)
        notice.set_css_classes(["td-tone-warning" if error else "td-secondary"])

        def clear():
            nonlocal notice_id
            notice_id = None
            notice.hide()
            return False

        notice_id = GLib.timeout_add(5500, clear)

    def execute(request, remote=False):

        op = request["op"]
        if op in ("list", "get"):
            return scenes.request(**request)
        if op == "sync" and not (
            request.get("save")
            or request.get("reset")
            or any(request.get(k) is not None for k in ("audio", "video", "nudge"))
        ):
            return scenes.request(**request)
        if remote:
            check(not form.get_visible(), "Finish the open scene edit first.")
        result = scenes.request(**request)
        if op == "sync":
            if result["active"]:
                display_scene()
            source = request.get("source")
            if source:
                target = inputs[source].name
                ms = result["inputs"][source]["delay_ms"]
            else:
                target = "video" if result["av_sync_ms"] < 0 else "audio"
                ms = abs(result["av_sync_ms"])
            actor = "Agent set" if remote else "Set"
            native.unsaved(bool(scenes.unsaved()))
            notify(f"{actor} {target} delay to {ms} ms in “{result['name']}”.")
            return result
        chooser.popdown()
        cmd_pop.popdown()
        form.set_visible(False)
        display_scene()
        verbs = {
            "save": "saved",
            "recall": "recalled",
            "create": "created",
            "duplicate": "duplicated",
            "delete": "deleted",
            "rename": "renamed",
            "revert": "restored",
            "update": "updated",
        }
        name = request.get("target") or request.get("name") or scenes.active
        notify(
            ("Agent " if remote else "Scene ") + verbs[op] + f" “{name}”."
            if remote
            else f"{verbs[op].capitalize()} “{name}”."
        )
        return result

    def perform(op, name="", **kw):
        try:
            execute(dict(op=op, name=name, **kw))
        except (ValueError, OSError) as exc:
            notify(str(exc), True)

    def save_all():
        try:
            for name in scenes.unsaved():
                scenes.request("save", name)
        except (ValueError, OSError) as exc:
            notify(str(exc), True)
        changed()

    save = save_all

    def edit(op):
        nonlocal editing
        cmd_pop.popdown()
        editing = op
        if op == "revert":
            perform(op)
            return
        name = scenes.active
        deleting = op == "delete"
        form_title.set_text(
            {
                "create": "New scene",
                "rename": "Rename scene",
                "duplicate": "Duplicate scene",
                "delete": f"Delete “{name}” and switch to “{next((n for n in scenes.saved if n != name), '')}”?",
            }[op]
        )
        form_title.set_ellipsize(Pango.EllipsizeMode.END)
        confirm.set_label(
            {
                "create": "Create and switch",
                "rename": "Rename",
                "duplicate": "Duplicate",
                "delete": "Delete",
            }[op]
        )
        if deleting:
            confirm.remove_css_class("suggested-action")
            confirm.add_css_class("td-destructive")
        else:
            confirm.remove_css_class("td-destructive")
            confirm.add_css_class("suggested-action")
        copy_mix.set_visible(op == "create")
        copy_mix.set_active(True)
        entry.set_visible(not deleting)
        entry.set_text("" if op == "create" else name + (" copy" if op == "duplicate" else ""))
        form.set_visible(True)
        if not deleting:
            entry.grab_focus()

    def commit():
        name = entry.get_text().strip()
        if editing == "delete":
            old = scenes.active
            # The user explicitly confirms the destination before deleting the current scene.
            dest = next(n for n in scenes.saved if n != old)
            scenes.activate(dest)
            try:
                execute({"op": "delete", "name": old})
            except (ValueError, OSError) as exc:
                scenes.activate(old)
                notify(str(exc), True)
        elif editing == "create":
            perform("create", name, empty=not copy_mix.get_active(), recall=True)
        else:
            perform(editing, scenes.active, target=name, recall=editing == "duplicate")

    editing = None
    for c in channels:
        c.scale.connect("value-changed", changed)
        if not c.master:
            c.delay.connect("value-changed", changed)
    for b in (duck, limit):
        b.connect("toggled", changed)
    display_scene()
    keys = Gtk.EventControllerKey()

    def shortcuts(_, key, code, state):
        if not root.get_mapped():
            return False
        if key == Gdk.KEY_Escape and form.get_visible():
            form.set_visible(False)
            return True
        if state & Gdk.ModifierType.ALT_MASK and Gdk.KEY_1 <= key <= Gdk.KEY_9:
            index = key - Gdk.KEY_1
            if index < len(scenes.saved):
                perform("recall", list(scenes.saved)[index])
            return True
        if state & Gdk.ModifierType.CONTROL_MASK and key == Gdk.KEY_s:
            perform("save")
            return True

        return False

    keys.connect("key-pressed", shortcuts)
    window.add_controller(keys)
    monitor = Monitor(engine, access, band, execute, scenes, notify)
    engine.disconnect = monitor.revoke

    strips = {**inputs, "mix": master}

    def refresh():
        nonlocal updating, running
        s = native.snapshot()
        running = bool(s[0])
        if master.mute.get_active() != bool(s[1]):
            updating = True
            master.mute.set_active(bool(s[1]))
            updating = False
        master.mute.set_sensitive(running)
        engine.poll(s)
        monitor.poll(s)
        warning = engine.scan_error
        if engine.status.get("roland") == "off":
            warning = (
                "The system's sound settings have the piano turned off. "
                "Choose Refresh routes to turn it on."
            )
        if engine.blocked:
            warning = "An input disconnected. Use Refresh routes to reconnect it."
        if running and "different route" in engine.routes.values():
            warning = "Discord uses a different input. Check its camera and microphone."
        routing.set_visible(bool(warning))
        routing.set_text(warning)
        for i, (key, c) in enumerate(strips.items()):
            c.update(engine.meters[key])
            if key != "mix":
                delay = c.delay.get_value_as_int()
                desc = c.desc + (f" · +{delay} ms" if delay else "")
                if i:
                    desc += STATUS.get(engine.status.get(key, "connecting"), "")
                elif not running:
                    desc += " · Capture stopped"
                elif not s[8]:
                    desc += " · Off in Capture"
                if c.desc_label.get_text() != desc:
                    c.desc_label.set_text(desc)
                    c.desc_label.set_tooltip_text(desc)
        return True

    timer = GLib.timeout_add(70, refresh)


def stop():
    if timer:
        GLib.source_remove(timer)
    if monitor:
        monitor.close()
    if engine:
        engine.close()
