    // Native forms of the scenery scripts that cost most on the DSi in Hotland, the Core and the way to
    // the barrier, included in GameSession::Impl next to the battles' (battle_natives.inc has the table
    // and the helpers; the same rules hold: check everything first, then change what the script would).

    // The part of the room the canvas shows. ok is false when it is not known (nothing is then left out).
    struct RoomWindow {
        double left = 0, top = 0, right = 0, bottom = 0;
        bool ok = false;
        bool shows(double x0, double y0, double x1, double y1) const {
            return !ok || (x1 >= left && x0 <= right && y1 >= top && y0 <= bottom);
        }
    };
    const RoomWindow &room_window(const Canvas &target) {
        const auto view = assets.view_state();
        const int width = target.width(), height = target.height();
        const double scale = target.render_scale();
        if (std::memcmp(view.data(), room_window_view.data(), sizeof view) != 0 || width != room_window_width ||
            height != room_window_height || scale != room_window_scale) {
            room_window_view = view;
            room_window_width = width;
            room_window_height = height;
            room_window_scale = scale;
            room_window_now = {};
            if (view[2] > 0 && view[3] > 0 && scale > 0) // a pixel more on each side
                room_window_now = {view[0] + (-1 / scale - view[4]) / view[2], view[1] + (-1 / scale - view[5]) / view[3],
                                   view[0] + ((width + 1) / scale - view[4]) / view[2],
                                   view[1] + ((height + 1) / scale - view[5]) / view[3], true};
        }
        return room_window_now;
    }
    std::array<double, 6> room_window_view{};
    int room_window_width = -1, room_window_height = -1;
    double room_window_scale = 0;
    RoomWindow room_window_now;
    static int bceil(double v) { return v <= 0 ? 0 : static_cast<int>(std::ceil(v)); } // turns of for (i = 0; i < v; i++)
    void bput(Instance &self, Value *slot, const char *name, Value value) {
        if (slot)
            *slot = std::move(value);
        else
            self.vars[name] = std::move(value);
    }

    // The puffs of Hotland's springs (obj_bouncersteam), Create:
    //   x += 10; y += 10; image_angle = random(360); image_xscale = image_yscale = size = 0.4; alarm[0] = 0
    //   direction = 80 + random(20); speed = 3; friction = 0.1
    [[gnu::noinline]] bool room_steam_create(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("x", "y", "image_angle", "image_xscale", "image_yscale", "size", "alarm[0]", "direction",
                                 "speed", "friction"))
            return false;
        if (const auto &before = self->ensure_cached_vars(); !bplain({before.x, before.y}) || !before.friction)
            return false;
        self->vars["size"] = 0.4;
        auto &cv = self->ensure_cached_vars();
        native_add_int(*cv.x, 10);
        native_add_int(*cv.y, 10);
        *cv.image_angle = canonical_double(random) * 360;
        *cv.image_xscale = 0.4;
        *cv.image_yscale = 0.4;
        *cv.alarm[0] = std::int32_t{0};
        *cv.direction = canonical_double(random) * 20 + 80;
        motion_written(*self);
        *cv.speed = std::int32_t{3};
        bturn(cv);
        *cv.friction = 0.1;
        native_geometry_write(*self);
        return true;
    }
    // Its springs, each step, while nobody is on them (con 0): btime -= 1.
    [[gnu::noinline]] bool room_spring_step(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("btime", "con", "goldshift", "gold"))
            return false;
        static constexpr std::array<const char *, 4> names{"btime", "con", "goldshift", "gold"};
        Value **const s = bvars(*self, names);
        if (!s || bv(s[1]) != 0 || (bcmp(bv(s[2]), 1, 3) && bcmp(bv(s[3]), 1, 3)))
            return false;
        native_add_int(*s[0], -1);
        return true;
    }
    // if (con == 0) instance_create(x, y, obj_bouncersteam); alarm[1] = 10
    [[gnu::noinline]] bool room_spring_alarm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("con", "x", "y", "alarm[1]"))
            return false;
        static constexpr std::array<const char *, 4> names{"btime", "con", "goldshift", "gold"};
        Value **const s = bvars(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s || !bplain({cv.x, cv.y}))
            return false;
        if (bcmp(bv(s[1]), 0, 3)) {
            const std::array<Value, 3> args{*cv.x, *cv.y, Value{std::int32_t{1534}}};
            call_with_target(native_create_target, "instance_create", args, self, InstancePtr{});
        }
        *self->ensure_cached_vars().alarm[1] = std::int32_t{10};
        return true;
    }
    // Hotland's cogs: see native_cogsmall_draw, which this one replaces: the teeth of a cog out of the
    // window are not worked out.
    [[gnu::noinline]] bool room_cog_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "i", "ck", "cogno", "offx", "offy", "x", "y"))
            return false;
        static constexpr std::array<const char *, 6> names{"siner", "ck", "cogno", "offx", "offy", "i"};
        Value **const s = var_slots(*self, names);
        for (int k = 0; k < 5; ++k)
            if (!s[k] || !native_plain(*s[k]))
                return false;
        const auto &cv = self->ensure_cached_vars();
        if (!bplain({cv.x, cv.y, cv.image_xscale, cv.image_yscale, cv.sprite_index}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale), ys = bv(cv.image_yscale), teeth = bv(s[2]),
                     off_x = bv(s[3]), off_y = bv(s[4]);
        const bool big = bcmp(xs, 2, 5);
        if (!(teeth <= 64) || big == bcmp(xs, 2, 1))
            return false;
        if (bcmp(bv(s[1]), 0, 3))
            native_add_int(*s[0], 6);
        if (bcmp(bv(s[1]), 1, 3))
            native_add_int(*s[0], -6);
        const double base = bv(s[0]);
        Canvas &target = builtin_prologue();
        const int count = bceil(teeth);
        const double span = std::max(std::fabs(xs), std::fabs(ys)),
                     reach = 40 * span + std::fabs(off_x) + std::fabs(off_y) + 8;
        const bool shown = room_window(target).shows(x - reach, y - reach, x + reach, y + reach);
        if (count > 0) {
            draw_color = 128;
            target.color(draw_color);
        }
        if (shown) {
            const double k = big ? 0.4 : 0.3;
            for (int i = 0; i < count; ++i) {
                double sine = 0, cosine = 0;
                flame_sincos((i / teeth * 360 + base) * 3.141592653589793 / 180, sine, cosine);
                assets.draw_circle(target, x - k * xs + 8 * cosine * xs, y - k * ys + -8.0 * sine * ys, 2 * xs, false);
            }
            if (big)
                bsprite(target, 976, 0, x + off_x, y + off_y, xs / 2.0, ys / 2.0);
            else
                bsprite(target, static_cast<int>(bv(cv.sprite_index)), 0, x + off_x, y + off_y, xs, ys);
        }
        bput(*self, s[5], "i", std::int32_t{count});
        return true;
    }
    // The dark lower edge of Hotland's ground: see native_bottomedge_draw; only the pieces in the window.
    [[gnu::noinline]] bool room_bottomedge_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "i", "x", "y", "image_xscale"))
            return false;
        static constexpr std::array<const char *, 2> names{"siner", "i"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s[0] || !native_plain(*s[0]) || !bplain({cv.x, cv.y, cv.image_xscale}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale);
        if (!(xs >= 0 && xs < 4096))
            return false;
        native_add_int(*s[0], 1);
        Canvas &target = builtin_prologue();
        const RoomWindow &window = room_window(target);
        const int count = bceil(xs);
        if (window.shows(x, y, x + 20 * xs + 20, y + 21)) {
            const double frame = bv(s[0]) / 2.0;
            int first = 0, last = count;
            if (window.ok) {
                first = std::max(0, static_cast<int>((window.left - x) / 20) - 1);
                last = std::min(count, static_cast<int>((window.right - x) / 20) + 2);
            }
            for (int i = first; i < last; ++i)
                bsprite(target, i == 0 ? 980 : i == xs - 1 ? 983 : 979, frame, x + i * 20, y, 1, 1, 0, 0xffffff, draw_alpha);
            if (current_room == 171)
                bsprite(target, 978, 0, x, y + 19, 20 * xs, 1);
        }
        draw_color = 0;
        target.color(draw_color);
        bput(*self, s[1], "i", std::int32_t{count});
        return true;
    }
    // siner += 1; for (i = 0; i < image_yscale; i++) draw_sprite_ext(i == 0 ? 982 : sprite_index, image_index,
    //   x (+ cos((siner + i * 4) / 12) * 10), y + i * 40, 1, 1, 0, c_white, abs(sin(siner / 16)))
    // (abs(sin(i / 2 - siner / 12)) for the ones that sway).
    template <bool Sway> [[gnu::noinline]] bool room_rededge_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "i", "x", "y", "image_yscale", "image_index", "sprite_index"))
            return false;
        static constexpr std::array<const char *, 2> names{"siner", "i"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s[0] || !native_plain(*s[0]) || !blook(cv) || !(bv(cv.image_yscale) < 4096))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), frame = bv(cv.image_index);
        native_add_int(*s[0], 1);
        const double siner = bv(s[0]);
        const int own = static_cast<int>(bv(cv.sprite_index)), count = bceil(bv(cv.image_yscale));
        Canvas &target = builtin_prologue();
        const RoomWindow &window = room_window(target);
        const double reach_x = assets.sprite_exists(own) ? assets.sprite(own).width + 60.0 : 1e9,
                     reach_y = assets.sprite_exists(own) ? assets.sprite(own).height + 40.0 : 1e9;
        double alpha = -1;
        for (int i = 0; i < count; ++i) {
            const double at = y + i * 40;
            if (!window.shows(x - reach_x, at - reach_y, x + reach_x, at + reach_y))
                continue;
            if (Sway || alpha < 0)
                alpha = std::fabs(flame_sin(Sway ? i / 2.0 - siner / 12.0 : siner / 16.0));
            bsprite(target, i == 0 ? 982 : own, frame, Sway ? x + flame_sin((siner + i * 4) / 12.0, true) * 10 : x, at, 1, 1, 0,
                    0xffffff, alpha);
        }
        bput(*self, s[1], "i", std::int32_t{count});
        return true;
    }
    // Hotland's lasers, blue and orange, but for the step they are switched in (their picture changes).
    //   siner += 1; draw_sprite(sprite_index, image_index, x, y)
    //   if (active != 2) { draw_set_alpha(abs(sin(siner / 3)) / 2 + 0.5); if (active == 0) { draw_set_alpha(0.3);
    //     image_speed = 0 } else image_speed = 0.5; blue 1: colour 16754964, sprite_index = 1956; blue 2: 4235519, 1955
    //     ossafe_fill_rectangle(x + 8, y + 16, x + 11, y + 320); if (active == 1 && activebuffer < 0)
    //       if (collision_rectangle(x + 9, y + 18, x + 10, y + 320, obj_mainchara, 0, 1)) event_user(0) }
    //   else sprite_index = 1957; draw_set_alpha(1); if (ex == 1 && !instance_exists(OBJ_WRITER)) { alarm[3] = 1;
    //   ex = 0 } activebuffer -= 1; if (active != 1) activebuffer = 1
    [[gnu::noinline]] bool room_laser_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "active", "blue", "ex", "activebuffer", "x", "y", "sprite_index", "image_index",
                                 "image_speed", "alarm[3]"))
            return false;
        static constexpr std::array<const char *, 5> names{"siner", "active", "blue", "ex", "activebuffer"};
        Value **s = bvars(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s || !blook(cv) || !native_plain(*cv.image_speed))
            return false;
        const double active = bv(s[1]), blue = bv(s[2]), x = bv(cv.x), y = bv(cv.y), picture = bv(cv.sprite_index);
        const bool off = bcmp(active, 2, 3), first = bcmp(blue, 1, 3), second = bcmp(blue, 2, 3);
        if (picture != (off ? 1957 : first ? 1956 : second ? 1955 : picture) || (!off && !first && !second) ||
            bcmp(bv(s[3]), 1, 3))
            return false;
        native_add_int(*s[0], 1);
        Canvas &target = builtin_prologue();
        const RoomWindow &window = room_window(target);
        const bool shown = window.shows(x - 1, y - 1, x + 21, y + 322);
        if (shown)
            bsprite(target, static_cast<int>(picture), bv(cv.image_index), x, y, 1, 1, 0, 0xffffff, draw_alpha);
        if (!off) {
            const bool idle = bcmp(active, 0, 3);
            if (idle)
                *cv.image_speed = std::int32_t{0};
            else
                *cv.image_speed = 0.5;
            draw_color = first ? 16754964 : 4235519;
            target.color(draw_color);
            if (shown) {
                target.alpha(idle ? 0.3 : std::fabs(flame_sin(bv(s[0]) / 3.0)) / 2.0 + 0.5);
                native_ossafe_fill(target, x + 8, y + 16, x + 11, y + 320);
            }
            draw_alpha = 1;
            target.alpha(1);
            if (bcmp(active, 1, 3) && bcmp(bv(s[4]), 0, 1)) {
                bool hit = false;
                visit_target_candidates(1576, [&](const InstancePtr &i) {
                    if (!i->alive || i->deactivated || i == self)
                        return false;
                    const auto b = bounds(*i);
                    return hit = b.valid && x + 10 >= b.left && x + 9 < b.right && y + 320 >= b.top && y + 18 < b.bottom;
                });
                if (hit) {
                    bevent(self, 0);
                    s = bvars(*self, names);
                    if (!s)
                        return true;
                    draw_alpha = 1;
                    builtin_prologue().alpha(1);
                    if (bcmp(bv(s[3]), 1, 3) && !bfirst(784, self)) {
                        *self->ensure_cached_vars().alarm[3] = std::int32_t{1};
                        *s[3] = std::int32_t{0};
                    }
                }
            }
        } else {
            draw_alpha = 1;
            target.alpha(1);
        }
        native_add_int(*s[4], -1);
        if (!bcmp(bv(s[1]), 1, 3))
            *s[4] = std::int32_t{1};
        return true;
    }
    // The Core's strips of light: if (instance_exists(1185)) depth = 1185.depth + 1; siner += 1 (0 without
    // power); a picture at siner / 6 every 20 pixels (_m), or one end of the strip.
    template <bool Middle> [[gnu::noinline]] bool room_lightstrip_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "powered", "i", "x", "y", "image_xscale", "depth"))
            return false;
        static constexpr std::array<const char *, 3> names{"siner", "powered", "i"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s[0] || !s[1] || !bplain({s[0], s[1], cv.x, cv.y, cv.image_xscale, cv.depth}) || !(bv(cv.image_xscale) < 4096))
            return false;
        if (const InstancePtr over = bfirst(1185, self)) {
            const Value *const depth = over->ensure_cached_vars().depth;
            if (!depth || !native_plain(*depth) || bv(depth) + 1 != bv(cv.depth))
                return false; // the bytecode moves it
        }
        if (bcmp(bv(s[1]), 1, 3))
            native_add_int(*s[0], 1);
        else
            *s[0] = std::int32_t{0};
        const double x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale), frame = bv(s[0]) / 6.0;
        Canvas &target = builtin_prologue();
        const RoomWindow &window = room_window(target);
        if (Middle) {
            if (xs < 0)
                return true;
            const int count = bceil(xs);
            if (window.shows(x, y, x + 20 * xs + 20, y + 7))
                for (int i = 0; i < count; ++i)
                    if (window.shows(x + i * 20, y, x + i * 20 + 21, y + 7))
                        bsprite(target, 999, frame, x + i * 20, y, 1, 1, 0, 0xffffff, draw_alpha);
            bput(*self, s[2], "i", std::int32_t{count});
        } else {
            const bool left = bcmp(xs, 1, 3);
            const double at = left ? x : x - 20;
            if (window.shows(at, y, at + 21, y + 7))
                bsprite(target, left ? 998 : 1000, frame, at, y, 1, 1, 0, 0xffffff, draw_alpha);
        }
        return true;
    }
    // Muffet's webs: see native_spiderstrand_draw, which draws a strand the first time it is somewhere.
    // While x stays, siner, full, ofull and the colours stay too.
    [[gnu::noinline]] bool room_strand_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "full", "ofull", "col1", "col2", "firstx", "secondx", "x"))
            return false;
        static constexpr std::array<const char *, 7> names{"siner", "col1", "col2", "firstx", "secondx", "full", "ofull"};
        Value **const s = var_slots(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s[3] || !s[4] || !bplain({s[3], s[4], cv.x}))
            return false;
        const double x = bv(cv.x), siner = x / 2.0;
        if (!s[0] || !s[1] || !s[2] || !s[5] || !s[6])
            return native_spiderstrand_draw(self);
        if (!std::holds_alternative<double>(*s[0]) || std::bit_cast<std::uint64_t>(std::get<double>(*s[0])) != std::bit_cast<std::uint64_t>(siner)) {
            const double full = std::sin(siner / 4.0) * 127 + 127, other = std::cos(siner / 4.0) * 127 + 127;
            const auto grey = [](double v) {
                return static_cast<std::int32_t>(static_cast<unsigned>(std::clamp(v, 0.0, 255.0)) * 0x10101u);
            };
            *s[0] = siner;
            *s[5] = full;
            *s[6] = other;
            *s[1] = grey(full);
            *s[2] = grey(other);
        }
        const double x1 = x + bv(s[3]), x2 = x + bv(s[4]);
        Canvas &target = builtin_prologue();
        if (room_window(target).shows(std::min(x1, x2) - 2, -2, std::max(x1, x2) + 2, 161)) {
            const auto a = static_cast<unsigned>(bv(s[1])), b = static_cast<unsigned>(bv(s[2]));
            target.alpha(0.5);
            target.color((((a >> 16 & 255) + (b >> 16 & 255)) / 2) << 16 | (((a >> 8 & 255) + (b >> 8 & 255)) / 2) << 8 |
                         ((a & 255) + (b & 255)) / 2);
            assets.draw_line(target, x1, 0, x2, 159, 1);
            target.color(draw_color);
        }
        draw_alpha = 1;
        target.alpha(1);
        return true;
    }
    // if (grey == 1) { image_speed = 0.25; if (image_index >= 2.5) image_index = 3 }
    [[gnu::noinline]] bool room_puzzletile_end(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("grey", "image_speed", "image_index"))
            return false;
        static constexpr std::array<const char *, 1> names{"grey"};
        Value **const s = bvars(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s || !bplain({cv.image_speed, cv.image_index}))
            return false;
        if (bcmp(bv(s[0]), 1, 3)) {
            *cv.image_speed = 0.25;
            if (bcmp(bv(cv.image_index), 2.5, 5) && !(cv.image_index->index() == 0 && std::get<std::int32_t>(*cv.image_index) == 3)) {
                *cv.image_index = std::int32_t{3};
                note_instance_geometry_write(&self->vars, "image_index");
            }
        }
        return true;
    }
    // The puzzle's water tiles: if (collision_rectangle(x + 5, y + 5, x + 15, y + 15, 1214, 0, 1)) { a splash
    // the first time } else splash = 0
    [[gnu::noinline]] bool room_watertile_step(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("splash", "x", "y"))
            return false;
        static constexpr std::array<const char *, 1> names{"splash"};
        Value **const s = bvars(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s || !bplain({cv.x, cv.y}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y);
        bool hit = false;
        visit_target_candidates(1214, [&](const InstancePtr &i) {
            if (!i->alive || i->deactivated || i == self)
                return false;
            const auto b = bounds(*i);
            return hit = b.valid && x + 15 >= b.left && x + 5 < b.right && y + 15 >= b.top && y + 5 < b.bottom;
        });
        if (!hit)
            *s[0] = std::int32_t{0};
        else if (bcmp(bv(s[0]), 0, 3))
            return false;
        return true;
    }
    // if (active == 1) ss += 1; for (i = 0; i < 7; i++) draw_sprite(1927, ss / 4, x + 20 * i, y)
    [[gnu::noinline]] bool room_belt_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("active", "ss", "i", "x", "y"))
            return false;
        static constexpr std::array<const char *, 3> names{"active", "ss", "i"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s[0] || !s[1] || !bplain({s[0], s[1], cv.x, cv.y}))
            return false;
        if (bcmp(bv(s[0]), 1, 3))
            native_add_int(*s[1], 1);
        const double x = bv(cv.x), y = bv(cv.y), frame = bv(s[1]) / 4.0;
        Canvas &target = builtin_prologue();
        if (room_window(target).shows(x, y, x + 141, y + 21))
            for (int i = 0; i < 7; ++i)
                bsprite(target, 1927, frame, x + 20 * i, y, 1, 1, 0, 0xffffff, draw_alpha);
        bput(*self, s[2], "i", std::int32_t{7});
        return true;
    }
    // sn += 1; the top (986) at y, the bottom (984) at y + 16 + (image_yscale - 1) * 19 and a middle (985) at
    // y + 1 + i * 19 for (i = 0; i < image_yscale; i++), all at floor(sn / 4)
    [[gnu::noinline]] bool room_redpipe_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("sn", "i", "x", "y", "image_yscale"))
            return false;
        static constexpr std::array<const char *, 2> names{"sn", "i"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s[0] || !bplain({s[0], cv.x, cv.y, cv.image_yscale}) || !(bv(cv.image_yscale) < 4096))
            return false;
        native_add_int(*s[0], 1);
        const double x = bv(cv.x), y = bv(cv.y), ys = bv(cv.image_yscale), frame = std::floor(bv(s[0]) / 4.0);
        const int count = bceil(ys);
        Canvas &target = builtin_prologue();
        const RoomWindow &window = room_window(target);
        const auto piece = [&](int sprite, double at, double high) {
            if (window.shows(x, at, x + 7, at + high))
                bsprite(target, sprite, frame, x, at, 1, 1, 0, 0xffffff, draw_alpha);
        };
        if (window.shows(x, y - 20, x + 7, y + 22)) // the ends on their own: a pipe can be a screen long
            piece(986, y, 6);
        piece(984, y + 16 + (ys - 1) * 19, 6);
        int first = 0, last = count;
        if (window.ok) {
            first = std::max(0, static_cast<int>((window.top - y) / 19) - 2);
            last = std::min(count, static_cast<int>((window.bottom - y) / 19) + 2);
        }
        for (int i = first; i < last; ++i)
            piece(985, y + 1 + i * 19, 20);
        bput(*self, s[1], "i", std::int32_t{count});
        return true;
    }
    // Hotland's vents of blue fire (obj_piper_bluejet): the bytecode's own sums, in f_l and timer.
    [[gnu::noinline]] bool room_bluejet_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("timer", "f_l", "f_d", "x", "y"))
            return false;
        static constexpr std::array<const char *, 3> names{"timer", "f_l", "f_d"};
        Value **const s = bvars(*self, names);
        const auto &cv = self->ensure_cached_vars();
        if (!s || !bplain({cv.x, cv.y}))
            return false;
        native_add_int(*s[0], 1);
        const double x = bv(cv.x), y = bv(cv.y);
        Canvas &target = builtin_prologue();
        const bool shown = room_window(target).shows(x - 24, y - 90, x + 40, y + 60);
        if (shown) {
            bsprite(target, 987, 0, x, y, 1, 1, 0, 0xffffff, draw_alpha);
            bsprite(target, 988, 0, x, y + bv(s[1]) * 3, 1, 1, 0, 0xffffff, draw_alpha);
        }
        if (bcmp(bv(s[0]), 30, 3)) {
            *s[1] = std::int32_t{0};
            *s[2] = std::int32_t{1};
        }
        if (bcmp(bv(s[0]), 30, 6) && bcmp(bv(s[0]), 50, 1)) {
            *s[1] = bv(s[1]) + 0.2;
            if (bcmp(bv(s[1]), 1, 5))
                *s[0] = std::int32_t{50};
        }
        if (bcmp(bv(s[0]), 50, 5) && bcmp(bv(s[0]), 70, 1))
            *s[1] = 1 - std::sin(bv(s[0]) * 1.5) * 0.1;
        if (bcmp(bv(s[0]), 70, 5)) {
            *s[1] = bv(s[1]) - 0.2;
            if (bcmp(bv(s[1]), 0, 2)) {
                *s[1] = std::int32_t{0};
                *s[2] = std::int32_t{0};
                *s[0] = std::int32_t{0};
            }
        }
        if (shown && bcmp(bv(s[2]), 1, 3)) {
            const double length = bv(s[1]);
            bsprite(target, 975, 0, x + 7, y + 8 + length * 3, 0.5 + length / 2.0, length, 0, 0xffffff, length);
        }
        return true;
    }
    // The barrier's tunnel (obj_finalbarrier, a hundred of them), Draw: scr_colorcycle() moves the three
    // channels c[] up by 2 or down by 3, as u[] says, between 10 and 250; then color, and a rectangle to
    // the middle of the room.
    int room_colorcycle_code = -1;
    [[gnu::noinline]] bool room_barrier_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("i", "c", "u", "color", "m", "x", "y") || scripts.size() <= 29 || room_colorcycle_code < 0 ||
            scripts[29] != room_colorcycle_code)
            return false;
        static constexpr std::array<const char *, 5> names{"m", "color", "i", "c", "u"};
        Value **const s = var_slots(*self, names);
        const auto &cv = self->ensure_cached_vars();
        Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (!s[0] || !s[1] || !s[2] || !s[3] || !s[4] || !room_w || !room_h || !bplain({s[0], cv.x, cv.y, room_w, room_h}) ||
            bv(s[0]) == 0)
            return false;
        auto *const c = std::get_if<ArrayPtr>(s[3]), *const u = std::get_if<ArrayPtr>(s[4]);
        if (!c || !u || !*c || !*u)
            return false;
        bown(c);
        bown(u);
        std::array<Value *, 3> channel{}, up{};
        for (int k = 0; k < 3; ++k) {
            channel[static_cast<std::size_t>(k)] = (*c)->elements.find(k);
            up[static_cast<std::size_t>(k)] = (*u)->elements.find(k);
        }
        if (!bplain({channel[0], channel[1], channel[2], up[0], up[1], up[2]}))
            return false;
        std::array<unsigned, 3> out{};
        for (std::size_t k = 0; k < 3; ++k) {
            const double now = bv(channel[k]);
            if (bcmp(now, 10, 1))
                *up[k] = std::int32_t{1};
            if (bcmp(now, 250, 6))
                *up[k] = std::int32_t{0};
            native_add_int(*channel[k], bcmp(bv(up[k]), 1, 3) ? 2 : -3);
            out[k] = static_cast<unsigned>(std::clamp(bv(channel[k]), 0.0, 255.0));
        }
        *s[2] = std::int32_t{3};
        *s[1] = static_cast<std::int32_t>(out[2] << 16 | out[1] << 8 | out[0]);
        const double m = bv(s[0]), width = bv(room_w), height = bv(room_h);
        bcolor(out[2] << 16 | out[1] << 8 | out[0]);
        native_ossafe_fill(builtin_prologue(), bv(cv.x), bv(cv.y), width / 2.0 + width / m, height / 2.0 + height / m);
        return true;
    }

    // The bosses' makers of sparks, and Asriel himself.
    // The lightning of Asriel's hands, Create.
    [[gnu::noinline]] bool room_handlightning_create(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("visible", "alarm[0]", "type", "image_alpha", "timer", "siner", "direction", "speed", "friction"))
            return false;
        auto &vars = self->vars;
        vars["type"] = std::int32_t{0};
        vars["timer"] = std::int32_t{0};
        const double siner = canonical_double(random) * 360;
        vars["siner"] = siner;
        auto &cv = self->ensure_cached_vars();
        *cv.visible = std::int32_t{0};
        *cv.alarm[0] = std::int32_t{1};
        *cv.image_alpha = std::int32_t{0};
        *cv.direction = canonical_double(random) * 360;
        motion_written(*self);
        *cv.speed = canonical_double(random) + 3;
        bturn(cv);
        *cv.friction = 0.1;
        native_geometry_write(*self);
        return true;
    }
    [[gnu::noinline]] bool room_handlightning_alarm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("type", "sprite_index", "image_xscale", "image_yscale", "image_angle", "visible", "image_alpha"))
            return false;
        static constexpr std::array<const char *, 1> names{"type"};
        Value **const s = bvars(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s || !bis(s[0], 0) || !cv.sprite_index || !native_plain(*cv.sprite_index) || !bplain({cv.image_index}) ||
            bv(cv.image_index) != 0)
            return false;
        *cv.sprite_index = std::int32_t{2472};
        *cv.image_xscale = 0.1;
        *cv.image_yscale = 0.1;
        *cv.image_angle = canonical_double(random) * 360;
        *cv.visible = std::int32_t{1};
        *cv.image_alpha = std::int32_t{0};
        native_geometry_write(*self);
        return true;
    }
    // Asriel's stars, Step: they glitter for 20 steps, wait, and burst (event_user(3), left to the bytecode).
    [[gnu::noinline]] bool room_stormstar_step(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "counter", "con", "big", "aa", "image_blend", "image_speed", "image_alpha", "image_xscale",
                                 "image_yscale"))
            return false;
        static constexpr std::array<const char *, 5> names{"siner", "counter", "con", "big", "aa"};
        Value **const s = bvars(*self, names);
        auto &cv = self->ensure_cached_vars();
        if (!s || !blook(cv) || !cv.image_speed)
            return false;
        const double con = bv(s[2]), count = bv(s[1]), big = bv(s[3]);
        if (bis(s[2], 4) || (bis(s[2], 2) && count >= 28.5))
            return false;
        native_add_int(*s[0], 1);
        if (bcmp(count, 20, 1))
            *cv.image_blend = bhsv(bv(s[0]) * 12, 100, 244);
        if (bcmp(con, 2, 3)) {
            if (bcmp(count, 20, 6)) {
                *cv.image_speed = 0.5;
                *cv.image_blend = std::int32_t{16777215};
            }
            native_add_int(*s[1], 1);
        }
        if (bcmp(con, 3, 3)) {
            const auto grow = [&](double by) {
                *cv.image_alpha = bv(cv.image_alpha) - 0.05;
                *cv.image_xscale = bv(cv.image_xscale) + by;
                *cv.image_yscale = bv(cv.image_yscale) + by;
                native_geometry_write(*self);
            };
            if (bcmp(big, 0, 3))
                grow(0.1);
            if (bcmp(big, 1, 3)) {
                *s[4] = std::int32_t{0};
                grow(0.2);
            }
        }
        return true;
    }
    // Asgore's embers, Create.
    [[gnu::noinline]] bool room_orangeparticle_create(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("size", "goalsize", "image_alpha", "gravity", "hspeed", "vspeed", "siner", "rr", "vv", "gg",
                                 "image_speed", "image_index"))
            return false;
        auto &vars = self->vars;
        const auto roll = [&](double most) { return canonical_double(random) * most; };
        vars["size"] = 0.4 + roll(0.8);
        vars["goalsize"] = 0.2 + roll(1.4);
        const double gravity = -0.1 + roll(0.1), hspeed = 2 + roll(-4);
        vars["siner"] = roll(360);
        vars["rr"] = roll(0.5) - 0.25;
        vars["vv"] = roll(0.5) - 0.25;
        vars["gg"] = 2 + roll(4);
        auto &cv = self->ensure_cached_vars();
        *cv.image_alpha = 0.9;
        motion_written(*self);
        *cv.gravity = gravity;
        *cv.hspeed = hspeed;
        *cv.vspeed = std::int32_t{-1};
        bvelocity(cv);
        *cv.image_speed = 0.25;
        *cv.image_index = roll(8);
        native_geometry_write(*self);
        return true;
    }
    // Asriel, while nothing of his script changes phase: the parts, swaying.
    [[gnu::noinline]] bool room_asriel_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("transform", "normal", "stetch", "siner", "rely", "yoff", "xoff", "torsorot", "specialarm", "shrug",
                                 "armrot_l", "armrot_r", "headx", "heady", "headrot", "shrug_x", "aligncon", "starcon", "bladecon",
                                 "guncon", "gonercon", "specialnormal", "sn", "arm_alpha"))
            return false;
        static constexpr std::array<const char *, 21> names{
            "transform", "normal", "stetch",   "siner",    "rely",     "torsorot", "specialarm", "shrug",         "armrot_l", "armrot_r", "headx",
            "heady",     "headrot", "aligncon", "starcon", "bladecon", "guncon",   "gonercon",   "specialnormal", "sn",       "arm_alpha"};
        enum { transform, normal, stetch, siner, rely, torsorot, specialarm, shrug, armrot_l, armrot_r, headx, heady, headrot,
               aligncon, starcon, bladecon, guncon, gonercon, specialnormal, sn, arm_alpha };
        std::array<Value *, 21> s;
        auto &cv = self->ensure_cached_vars();
        if (!bfind(*self, names, s) || !blook(cv))
            return false;
        const auto debug = native_global_number("debug"), face = native_global_number("faceemotion"),
                   mnfight = native_global_number("mnfight"), myfight = native_global_number("myfight"),
                   menu = native_global_number("bmenuno");
        const auto shrugs = bflag(20);
        if (!debug || !face || !mnfight || !myfight || !menu || !shrugs || bcmp(*debug, 1, 3))
            return false;
        const auto among = [&](int which, std::initializer_list<int> values) {
            for (const int v : values)
                if (bis(s[static_cast<std::size_t>(which)], v))
                    return true;
            return false;
        };
        if (among(aligncon, {1, 2, 4}) || among(starcon, {1, 3, 9, 12, 14}) || (bv(s[starcon]) >= 4.5 && bv(s[starcon]) < 9.5) ||
            among(bladecon, {1, 2, 3, 10, 11, 12}) || among(guncon, {1, 2, 3, 7, 8, 10}) ||
            among(gonercon, {1, 3, 5, 7, 10, 11, 13}) ||
            (bis(s[specialnormal], 0) && bcmp(*mnfight, 0, 3) && bcmp(*myfight, 0, 3) && (bcmp(*menu, 1, 3) || bcmp(*menu, 2, 3))))
            return false;
        const bool shrugging = bcmp(bv(s[shrug]), 1, 3);
        Value *const shrug_x = shrugging ? find_plain(*self, "shrug_x") : nullptr;
        if (shrugging && !shrug_x)
            return false;
        if (bcmp(bv(s[transform]), 1, 3))
            *s[stetch] = bv(s[stetch]) + 0.2;
        if (bcmp(bv(s[normal]), 1, 3)) {
            native_add_int(*s[siner], 1);
            const double at = bv(s[siner]);
            *s[rely] = bv(s[rely]) + flame_sin(at / 12.0);
            *cv.x = bv(cv.x) + flame_sin(at / 24.0, true) * 6;
            *cv.y = bv(cv.y) + flame_sin(at / 6.0) * 0.25;
            native_geometry_write(*self);
        }
        const double yoff = flame_sin(bv(s[siner]) / 6.0), x = bv(cv.x), y = bv(cv.y), low = bv(s[rely]), wide = 2 + bv(s[stetch]),
                     alpha = bv(cv.image_alpha), arm = bv(s[arm_alpha]), torso = bv(s[torsorot]), left = bv(s[armrot_l]),
                     right = bv(s[armrot_r]), sway = low * 1.2;
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        self->vars["yoff"] = yoff;
        self->vars["xoff"] = flame_sin(bv(s[siner]) / 3.0, true);
        Canvas &target = builtin_prologue();
        draw_color = 0;
        target.color(draw_color);
        draw_alpha = alpha;
        target.alpha(draw_alpha);
        native_ossafe_fill(target, x - 40, y + 20 + low, x + 42, y + 46 + low);
        draw_alpha = 1;
        target.alpha(1);
        const auto part = [&](int sprite, double frame, double at_x, double at_y, double xs, double turn, double shown) {
            bsprite(target, sprite, frame, at_x, at_y, xs, 2, turn, blend, shown);
        };
        part(2464, 0, x + yoff * 2, y + 168 - 112 + low * 0.9, wide, torso, alpha);
        part(2463, 0, x + yoff, y + 48 + low, wide, 0, alpha);
        part(2462, 0, x + yoff, y + 48 + low, wide, torso, alpha);
        part(2460, 0, x + 2, y + 34 + sway, wide, 0, alpha);
        const double special = bv(s[specialarm]);
        if (bcmp(special, 0, 3)) {
            if (bcmp(bv(s[shrug]), 0, 3)) {
                part(2458, 0, x - 28, y + 38 + sway, -wide, left, alpha);
                part(2458, 0, x + 30, y + 38 + sway, wide, right, alpha);
            }
            if (shrugging) {
                part(2459, 0, x - 28, y + 38 + sway, -2, left, alpha);
                part(2459, 0, x + 30, y + 38 + sway, 2, right, alpha);
            }
        }
        const bool one = bcmp(special, 1, 3);
        if (one || bcmp(special, 2, 3)) {
            part(2458, 0, x - 28, y + 38 + sway, -2, left, one ? arm : alpha);
            part(2458, 0, x + 30, y + 38 + sway, 2, right, arm);
        }
        part(2461, 0, x - 28, y + 26 + sway, -wide, 0, alpha);
        part(2461, 0, x + 30, y + 26 + sway, wide, 0, alpha);
        part(2465, 0, x, y + 22 + low, wide, 0, alpha);
        if (bcmp(bv(s[shrug]), 0, 3))
            part(2466, *face, x + bv(s[headx]), y + sway + bv(s[heady]), wide, bv(s[headrot]), alpha);
        if (shrugging) {
            native_add_int(*shrug_x, 1);
            part(2468, std::floor(bv(shrug_x) / 6.0), x + bv(s[headx]), y + sway + bv(s[heady]), wide, bv(s[headrot]), alpha);
        }
        if (bis(s[starcon], 13) && bcmp(alpha, 0, 6))
            *cv.image_alpha = alpha - 0.05;
        if (bcmp(bv(s[specialnormal]), 1, 3)) {
            native_add_int(*s[sn], 1);
            *cv.y = 50 + flame_sin(bv(s[sn]) / 8.0) * 4;
            native_geometry_write(*self);
        }
        const std::int32_t shrugs_now = bcmp(*shrugs, 1, 3) ? 1 : 0;
        *s[shrug] = shrugs_now;
        return true;
    }
    static Value *find_plain(Instance &self, const char *name) {
        const auto found = self.vars.find(name);
        return found == self.vars.end() || !native_plain(found->second) ? nullptr : &found->second;
    }
