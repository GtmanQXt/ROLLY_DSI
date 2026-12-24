    // Native forms of the battle scripts that cost most on the DSi, included in GameSession::Impl.
    // Each runs only when the game's bytecode is the one it copies (battle_natives below), checks
    // everything it needs before it changes anything, and returns false to let the bytecode run.
    bool bcmp(double a, double b, std::uint8_t kind) const { return compare_numbers(a, b, kind, comparison_epsilon); }
    static double bv(const Value *value) { return value_number(*value); }
    static bool bplain(std::initializer_list<const Value *> values) {
        for (const Value *value : values)
            if (!value || !native_plain(*value))
                return false;
        return true;
    }
    // The instance's variables named, all present and plain numbers.
    template <std::size_t N>
    static Value **bvars(Instance &self, const std::array<const char *, N> &names) {
        Value **const slot = var_slots(self, names);
        for (std::size_t k = 0; k < N; ++k)
            if (!slot[k] || !native_plain(*slot[k]))
                return nullptr;
        return slot;
    }
    // What a write to speed or direction leaves in hspeed and vspeed.
    static void bturn(Instance::CachedVars &cv) {
        // Bullets of a kind share a few directions and a speed: the last answers are kept.
        struct Turn {
            double direction = 0, speed = 0, across = 0, down = -0.0;
        };
        static Turn turns[16];
        const double direction = bv(cv.direction), speed = bv(cv.speed);
        const auto a = std::bit_cast<std::uint64_t>(direction), b = std::bit_cast<std::uint64_t>(speed);
        const auto mixed = static_cast<std::uint32_t>(a ^ a >> 32 ^ b ^ b >> 32) * 2654435761u;
        auto &turn = turns[mixed >> 28];
        if (std::bit_cast<std::uint64_t>(turn.direction) != a || std::bit_cast<std::uint64_t>(turn.speed) != b) {
            const double rad = direction * 3.141592653589793 / 180;
            turn = {direction, speed, speed * std::cos(rad), -speed * std::sin(rad)};
        }
        *cv.hspeed = turn.across;
        *cv.vspeed = turn.down;
    }
    // What a write to hspeed or vspeed leaves in speed and direction.
    static void bvelocity(Instance::CachedVars &cv) {
        const double h = bv(cv.hspeed), v = bv(cv.vspeed);
        *cv.speed = gml_length(h, v);
        if (h != 0 || v != 0)
            *cv.direction = gml_direction(-v, h);
    }
    void bdestroy(const InstancePtr &self) {
        call_with_target(native_destroy_target, "instance_destroy", {}, self, InstancePtr{});
    }
    void bevent(const InstancePtr &self, int which) {
        const std::array<Value, 1> user{Value{std::int32_t{which}}};
        call_with_target(native_event_user_target, "event_user", user, self, InstancePtr{});
    }
    void bcolor(unsigned color) {
        Canvas &target = builtin_prologue();
        draw_color = color;
        target.color(draw_color);
    }
    void balpha(double alpha) {
        Canvas &target = builtin_prologue();
        draw_alpha = alpha;
        target.alpha(draw_alpha);
    }
    // draw_sprite_ext with a frame that is never below 0.
    void bsprite(Canvas &target, int sprite, double frame, double x, double y, double xs, double ys, double angle = 0,
                 unsigned color = 0xffffff, double alpha = 1) {
        assets.draw_sprite(target, sprite, frame, x, y, xs, ys, angle, color, alpha);
    }
    static std::int32_t bhsv(double h, double s, double v) {
        const double hue = std::fmod(std::fmod(h, 256.0) + 256.0, 256.0) * 6 / 256;
        const double saturation = std::clamp(s, 0.0, 255.0) / 255, value = std::clamp(v, 0.0, 255.0) / 255;
        const double chroma = value * saturation, x = chroma * (1 - std::fabs(std::fmod(hue, 2.0) - 1));
        double r = 0, g = 0, b = 0;
        if (hue < 1)
            r = chroma, g = x;
        else if (hue < 2)
            r = x, g = chroma;
        else if (hue < 3)
            g = chroma, b = x;
        else if (hue < 4)
            g = x, b = chroma;
        else if (hue < 5)
            r = x, b = chroma;
        else
            r = chroma, b = x;
        const auto channel = [&](double c) { return static_cast<unsigned>(std::lround((c + value - chroma) * 255)); };
        return static_cast<std::int32_t>((channel(b) << 16) | (channel(g) << 8) | channel(r));
    }
    // global.idealborder: the battle box's left, right, top and bottom.
    bool bborder(std::array<double, 4> &out) const {
        const auto base = globals.find("idealborder");
        const auto *array = base == globals.end() ? nullptr : std::get_if<ArrayPtr>(&base->second);
        if (!array || !*array)
            return false;
        const auto length = (*array)->row_lengths.find(0);
        if (length == (*array)->row_lengths.end() || length->second < 4)
            return false;
        for (int k = 0; k < 4; ++k) {
            const Value *const at = (*array)->elements.find(k);
            if (!at || !native_plain(*at))
                return false;
            out[static_cast<std::size_t>(k)] = value_number(*at);
        }
        return true;
    }
    // The hearts (object 744) that collision_line and collision_rectangle would look at.
    struct BHearts {
        std::array<Bounds, 4> box;
        std::size_t count = 0;
        bool many = false;
    };
    BHearts bhearts(const InstancePtr &self) {
        BHearts out;
        visit_target_candidates(744, [&](const InstancePtr &instance) {
            if (!instance->alive || instance->deactivated || instance == self)
                return false;
            const auto b = bounds(*instance);
            if (!b.valid)
                return false;
            if (out.count == out.box.size()) {
                out.many = true;
                return true;
            }
            out.box[out.count++] = b;
            return false;
        });
        return out;
    }
    static bool bline_hits(const BHearts &hearts, double x, double y, double x2, double y2) {
        const double dx = x2 - x, dy = y2 - y;
        for (std::size_t k = 0; k < hearts.count; ++k) {
            const auto &b = hearts.box[k];
            double lo = 0, hi = 1;
            const auto clip = [&](double origin, double delta, double low, double high) {
                if (delta == 0)
                    return origin >= low && origin < high;
                double a = (low - origin) / delta, z = (high - origin) / delta;
                if (a > z)
                    std::swap(a, z);
                lo = std::max(lo, a);
                hi = std::min(hi, z);
                return lo <= hi;
            };
            if (clip(x, dx, b.left, b.right) && clip(y, dy, b.top, b.bottom))
                return true;
        }
        return false;
    }
    static bool bbox_hits(const BHearts &hearts, double x1, double y1, double x2, double y2) {
        for (std::size_t k = 0; k < hearts.count; ++k) {
            const auto &b = hearts.box[k];
            if (std::max(x1, x2) >= b.left && std::min(x1, x2) < b.right && std::max(y1, y2) >= b.top &&
                std::min(y1, y2) < b.bottom)
                return true;
        }
        return false;
    }
    static ArrayPtr *barray(Instance &self, const char *name, int size) {
        const auto found = self.vars.find(name);
        auto *array = found == self.vars.end() ? nullptr : std::get_if<ArrayPtr>(&found->second);
        if (!array || !*array)
            return nullptr;
        const auto length = (*array)->row_lengths.find(0);
        if (length == (*array)->row_lengths.end() || length->second < size)
            return nullptr;
        for (int k = 0; k < size; ++k)
            if (const Value *at = (*array)->elements.find(k); !at || !native_plain(*at))
                return nullptr;
        return array;
    }
    InstancePtr bfirst(int target, const InstancePtr &self) {
        if (target == -1)
            return self;
        InstancePtr found;
        visit_target_candidates(target, [&](const InstancePtr &instance) {
            if (!instance->alive || instance->deactivated)
                return false;
            found = instance;
            return true;
        });
        return found;
    }
    static Value badd(const Value &a, const Value &b) {
        const auto *x = std::get_if<std::int32_t>(&a), *y = std::get_if<std::int32_t>(&b);
        if (x && y)
            return static_cast<std::int32_t>(static_cast<std::uint32_t>(*x) + static_cast<std::uint32_t>(*y));
        return value_number(a) + value_number(b);
    }
    static void bown(ArrayPtr *array) { // a shared array is copied before a write
        if (array->use_count() > 1)
            *array = ArrayPtr(new ArrayValue(**array));
    }
    double bsprite_width(const Instance::CachedVars &cv) {
        const int id = static_cast<int>(bv(cv.sprite_index));
        return assets.sprite_exists(id) ? assets.sprite(id).width * bv(cv.image_xscale) : 0.0;
    }
    double bsprite_height(const Instance::CachedVars &cv) {
        const int id = static_cast<int>(bv(cv.sprite_index));
        return assets.sprite_exists(id) ? assets.sprite(id).height * bv(cv.image_yscale) : 0.0;
    }
    bool blook(const Instance::CachedVars &cv) { // the usual drawing variables, frame not below 0
        return bplain({cv.x, cv.y, cv.sprite_index, cv.image_index, cv.image_xscale, cv.image_yscale, cv.image_angle,
                       cv.image_blend, cv.image_alpha}) && bv(cv.image_index) >= 0 && bv(cv.image_blend) >= 0;
    }

    // An enemy turning to dust (obj_vaporized_new), four lines of its picture's text a frame: a
    // letter 85-121 skips that many columns, one 39-82 makes a speck per column (or a wide one).
    [[gnu::noinline]] bool battle_vaporized(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("line", "wd", "myread", "mydata", "spec", "ww", "mychar", "i", "dn", "ht_a", "blk"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"line", "wd", "finishedreading", "myread", "spec", "myvapor"};
        Value **const s = bvars(*self, names);
        const auto data = vars.find("mydata");
        if (!s || !blook(cv) || data == vars.end() || !value_is_string(data->second))
            return false;
        Value *const line = s[0], *const wd = s[1], *const finished = s[2], *const myread = s[3], *const spec = s[4],
                    *const vapor = s[5];
        const bool reading = bcmp(bv(finished), 0, 3);
        const Value text_holder = data->second;
        const std::string_view text = value_string_view(text_holder);
        double at = bv(myread);
        if (reading) {
            const auto end = text.rfind('~');
            if (end == std::string_view::npos || !(at >= 0) || at != std::floor(at) || at > static_cast<double>(end))
                return false;
        }
        const double x = bv(cv.x), y = bv(cv.y), width = bv(wd);
        const double ht_c = bv(line) * 2, ht_a = bsprite_height(cv) - ht_c, ht_b = y + ht_c;
        vars["dn"] = std::int32_t{1};
        vars["ht_a"] = ht_a;
        vars["ht_b"] = ht_b;
        vars["ht_c"] = ht_c;
        assets.draw_sprite_part(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), 0, ht_c, width,
                                ht_a, x, ht_b, bv(cv.image_xscale), bv(cv.image_yscale), 0xffffff, 1);
        if (!reading)
            return true;
        const bool wide = bcmp(width, 120, 6) && bcmp(bv(spec), 0, 3);
        auto read = static_cast<std::size_t>(at);
        const auto create = [&](double cx, double cy) {
            const std::array<Value, 3> args{Value{cx}, Value{cy}, Value{std::int32_t{192}}};
            return call_with_target(native_create_target, "instance_create", args, self, InstancePtr{});
        };
        for (int row = 0; row < 4; ++row) {
            int ww = 0, letter = 0, counted = -1;
            const double cy = y + bv(line) * 2;
            do {
                letter = read < text.size() ? static_cast<unsigned char>(text[read]) : '~';
                ++read;
                if (letter >= 84 && letter <= 121) {
                    ww += 2 * std::max(0, letter - 85);
                    counted = std::max(0, letter - 85);
                }
                if (letter >= 39 && letter <= 82) {
                    if (wide) {
                        const Value made = create(x + ww, cy);
                        vars["blk"] = made;
                        const int id = number(made);
                        if (id >= 0)
                            if (const InstancePtr keep = bfirst(id, self)) {
                                keep->vars["image_xscale"] = std::int32_t{letter - 40};
                                native_geometry_write(*keep);
                                const std::array<Value, 1> user{Value{std::int32_t{0}}};
                                call_with_target(native_event_user_target, "event_user", user, keep, self);
                            }
                        ww += (letter - 40) * 2;
                    } else {
                        for (int i = 0; i < letter - 40; ++i, ww += 2)
                            create(x + ww, cy + 2);
                        counted = std::max(0, letter - 40);
                    }
                }
            } while (letter != '}' && letter != '~');
            if (counted >= 0)
                vars["i"] = std::int32_t{counted};
            native_add_int(*line, 1);
            if (letter == '~' || row == 3) {
                vars["mychar"] = std::string(1, static_cast<char>(letter));
                vars["ww"] = std::int32_t{0};
                *myread = static_cast<std::int32_t>(read);
                native_set_color(Value{std::int32_t{16777215}}, self, InstancePtr{});
            }
            if (letter == '~') {
                *finished = std::int32_t{1};
                bdestroy(self);
                return true;
            }
            vars["alarm[0]"] = 1 + bv(vapor);
        }
        return true;
    }
    // The older dust (obj_vaporized) reads a one or a zero per column.
    [[gnu::noinline]] bool battle_vaporized_alarm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("line", "wd", "ht", "myread", "mydata", "mychar", "i"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"line", "wd", "finishedreading", "myread", "ht", "myvapor"};
        Value **const s = bvars(*self, names);
        const auto data = vars.find("mydata");
        if (!s || !bplain({cv.x, cv.y}) || data == vars.end() || !value_is_string(data->second))
            return false;
        Value *const line = s[0], *const wd = s[1], *const finished = s[2], *const myread = s[3], *const ht = s[4],
                    *const vapor = s[5];
        if (!bcmp(bv(finished), 0, 3))
            return true;
        const double read_at = bv(myread), vapor_n = bv(vapor);
        if (!(read_at >= 0) || read_at != std::floor(read_at) || !(bv(wd) < 5000) || bcmp(vapor_n, 1, 6))
            return false;
        const Value text_holder = data->second;
        const std::string_view text = value_string_view(text_holder);
        const double x = bv(cv.x), y = bv(cv.y), half = bv(wd) / 2;
        auto read = static_cast<std::int32_t>(read_at);
        int i = 0, letter = -1;
        const auto row = [&] {
            const double cy = y + bv(line) * 4;
            for (i = 0; bcmp(i, half, 1); ++i, ++read) {
                const auto at = static_cast<std::size_t>(std::max<std::int32_t>(0, read - 1));
                letter = at < text.size() ? static_cast<unsigned char>(text[at]) : -1;
                if (letter == '1') {
                    const std::array<Value, 3> args{Value{x + i * 2 - 2}, Value{cy}, Value{std::int32_t{194}}};
                    call_with_target(native_create_target, "instance_create", args, self, InstancePtr{});
                }
            }
        };
        row();
        if (bcmp(vapor_n, 0, 3)) {
            native_add_int(*line, 1);
            row();
        }
        native_add_int(*line, 1);
        vars["i"] = std::int32_t{i};
        vars["mychar"] = letter < 0 ? std::string{} : std::string(1, static_cast<char>(letter));
        *myread = read;
        if (bcmp(bv(line), bv(ht) / 2 - 4, 6))
            *finished = std::int32_t{1};
        else
            vars["alarm[0]"] = 1 + vapor_n;
        return true;
    }
    // Teeth of ice from the box's top and bottom (blt/obj_iceteeth), a wave of lines.
    [[gnu::noinline]] bool battle_iceteeth(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("i", "seed", "factor", "toothspeed", "toothdist", "toothxx", "toothyy", "vspeed", "y"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 4> names{"seed", "factor", "toothspeed", "toothdist"};
        std::array<double, 4> box;
        Value **s = bvars(*self, names);
        if (!s || !bplain({cv.y, cv.vspeed}) || !bborder(box) || !(box[1] - box[0] < 5000))
            return false;
        int count = 0;
        while (bcmp(box[0] + count * 5, box[1], 1))
            ++count;
        ArrayPtr *xx = barray(*self, "toothxx", count), *yy = barray(*self, "toothyy", count);
        BHearts hearts = bhearts(self);
        if (!xx || !yy || hearts.many)
            return false;
        bown(xx);
        bown(yy);
        bcolor(16777215);
        double seed = bv(s[0]), factor = bv(s[1]), speed = bv(s[2]), dist = bv(s[3]), y = bv(cv.y);
        Canvas *target = &builtin_prologue();
        int i = 0;
        for (; bcmp(box[0] + i * 5, box[1], 1); ++i) {
            Value *const vx = (*xx)->elements.find(i), *const vy = (*yy)->elements.find(i);
            if (!vx || !vy)
                break;
            const double ty = y + std::sin(seed + i * factor) * 30;
            double tx = value_number(*vx) + speed;
            if (bcmp(tx, box[1], 6))
                tx = box[0];
            if (bcmp(tx, box[0], 1))
                tx = box[0];
            *vx = tx;
            *vy = ty;
            if (bcmp(ty, box[2], 6))
                assets.draw_line(*target, tx, box[2], tx, ty, 1);
            if (bcmp(ty + dist, box[3], 1))
                assets.draw_line(*target, tx, box[3], tx, ty + dist, 1);
            for (int side = 0; side < 2; ++side) {
                if (!(side == 0 ? bline_hits(hearts, tx, box[2], tx, ty - 3) : bline_hits(hearts, tx, box[3], tx, ty + dist + 3)))
                    continue;
                self->vars["i"] = std::int32_t{i};
                bevent(self, 1);
                // The hit may have changed anything here.
                s = bvars(*self, names);
                xx = barray(*self, "toothxx", 1);
                yy = barray(*self, "toothyy", 1);
                hearts = bhearts(self);
                if (!s || !xx || !yy || !bborder(box))
                    return true;
                bown(xx);
                bown(yy);
                seed = bv(s[0]), factor = bv(s[1]), speed = bv(s[2]), dist = bv(s[3]);
                y = bv(self->ensure_cached_vars().y);
                target = &builtin_prologue();
            }
        }
        self->vars["i"] = std::int32_t{i};
        *s[3] = dist - bv(self->ensure_cached_vars().vspeed) * 2.15;
        if (bcmp(speed, 2.4, 1))
            *s[2] = speed + 0.08;
        return true;
    }
    // scr_waver_height(b, c): the sprite a row at a time, each shifted by a sine.
    [[gnu::noinline]] bool battle_waver_height(const InstancePtr &self, std::span<const Value> arguments) {
        if (arguments.size() < 2 || REGML_ENGINE_HAS_ANY("a", "b", "c", "i"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        const auto a_at = vars.find("a");
        if (a_at == vars.end() || !bplain({&a_at->second, &arguments[0], &arguments[1]}) || !blook(cv))
            return false;
        const double height = bsprite_height(cv), width = bsprite_width(cv), b = value_number(arguments[0]);
        if (!(height < 4000) || height != std::floor(height) || b == 0)
            return false;
        double a = value_number(a_at->second) + 1, c = value_number(arguments[1]);
        const double x = bv(cv.x), y = bv(cv.y), frame_at = bv(cv.image_index), alpha = bv(cv.image_alpha);
        const int sprite = static_cast<int>(bv(cv.sprite_index));
        Canvas &target = builtin_prologue();
        int i = static_cast<int>(height);
#if REGML_DSI
        // Rows less than half a pixel apart on this screen go together: one strip, not up to a dozen.
        double strip_x = 0;
        int strip_low = 0, strip_high = -1;
        const auto flush = [&] {
            if (strip_high >= strip_low)
                assets.draw_sprite_part(target, sprite, frame_at, 0, strip_low, width, strip_high - strip_low + 1, x + strip_x,
                                        y + strip_low, 1, 1, 0xffffff, alpha);
            strip_high = -1;
        };
#endif
        for (; i > 0; --i) {
            a += 1;
            if (bcmp(c, 0, 6))
                c -= 0.1;
            if (bcmp(c, 0, 1))
                c -= 0.1;
            const double shift = std::sin(a / b) * c;
#if REGML_DSI
            if (strip_high >= 0 && std::fabs(shift - strip_x) >= 1)
                flush();
            if (strip_high < 0) {
                strip_high = i;
                strip_x = shift;
            }
            strip_low = i;
#else
            assets.draw_sprite_part(target, sprite, frame_at, 0, i, width, 1, x + shift, y + i, 1, 1, 0xffffff, alpha);
#endif
        }
#if REGML_DSI
        if (strip_high >= 0)
            flush();
#endif
        vars["a"] = a;
        vars["b"] = arguments[0];
        vars["c"] = c;
        vars["i"] = std::int32_t{i};
        return true;
    }
    // scr_fx_waver_scanline(b, c, d): rows of a doubled sprite, each as tall as another sine.
    [[gnu::noinline]] bool battle_waver_scanline(const InstancePtr &self, std::span<const Value> arguments) {
        if (arguments.size() < 3 || REGML_ENGINE_HAS_ANY("a", "b", "c", "d", "i"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        const auto a_at = vars.find("a");
        if (a_at == vars.end() || !bplain({&a_at->second, &arguments[0], &arguments[1], &arguments[2]}) || !blook(cv))
            return false;
        const double height = bsprite_height(cv), width = bsprite_width(cv), b = value_number(arguments[0]);
        if (!(height < 4000) || b == 0)
            return false;
        double a = value_number(a_at->second) + 1;
        const double c = value_number(arguments[1]), d = value_number(arguments[2]);
        const double x = bv(cv.x), y = bv(cv.y), frame_at = bv(cv.image_index), alpha = bv(cv.image_alpha);
        const int sprite = static_cast<int>(bv(cv.sprite_index));
        Canvas &target = builtin_prologue();
        int i = 0;
        for (; bcmp(i, height, 1); ++i) {
            a += 1;
            const double tall = std::sin(a) * d;
#if REGML_DSI
            if (std::fabs(tall) < 0.3) // a quarter of a pixel here
                continue;
#endif
            assets.draw_sprite_part(target, sprite, frame_at, 0, i, width, tall, x + std::sin(a / b) * c, y + i * 2, 2, 2, 0xffffff,
                                    alpha);
        }
        vars["a"] = a;
        vars["b"] = arguments[0];
        vars["c"] = arguments[1];
        vars["d"] = arguments[2];
        vars["i"] = std::int32_t{i};
        return true;
    }
    // Asriel's rainbow (obj_roundedge): mirrored slices of a picture, larger outwards.
    [[gnu::noinline]] bool battle_roundedge(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("edge", "part", "w0", "h0", "col", "ftimer", "rotspeed", "image", "wp", "hp", "i", "color",
                                 "size", "side", "curx", "lside", "rside"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"edge", "part", "w0", "h0", "col", "ftimer", "rotspeed", "image"};
        Value **const s = bvars(*self, names);
        Value *const view_x = engine_ref(battle_refs[0], "view_xview[0]"), *const view_w = engine_ref(battle_refs[1], "view_wview[0]"),
                    *const room_w = engine_ref(battle_refs[2], "room_width");
        if (!s || !blook(cv) || !bplain({view_x, view_w, room_w}))
            return false;
        const double timer = bv(s[5]) + 1;
        if ((timer > 630 && timer < 686) || !(bv(s[1]) < 1000)) // the fade out and what follows it
            return false;
        if (bcmp(bv(s[0]), 0, 3))
            *s[0] = 0.1;
        if (bcmp(bv(s[1]), 0, 3))
            *s[1] = std::int32_t{1};
        const double part = bv(s[1]), wp = bv(s[2]) / part;
        vars["wp"] = wp;
        vars["hp"] = bv(s[3]) / part;
        vars["lside"] = *view_x;
        vars["rside"] = bv(view_x) + bv(view_w);
        vars["side"] = std::int32_t{0};
        vars["curx"] = std::int32_t{0};
        vars["size"] = std::int32_t{1};
        native_add_int(*s[4], 1);
        const std::int32_t color = bhsv(bv(s[4]), 233, 200);
        vars["color"] = color;
        if (bcmp(bv(s[4]), 254, 6))
            *s[4] = std::int32_t{0};
        const int image = static_cast<int>(bv(s[7]));
        const double frame_at = bv(cv.image_index), x = bv(cv.x), middle = bv(room_w) / 2, alpha = bv(cv.image_alpha);
        Canvas &target = builtin_prologue();
#if REGML_BLOCKSDS
        const bool below = dsi_battle_routing && dsi_battle_on();
#else
        constexpr bool below = false;
#endif
        int i = 0;
        bool mirrored = false;
        const auto strips = [&](int k) {
            const double off = wp * k;
            const auto tint = static_cast<unsigned>(color);
            const auto right = [&] { assets.draw_sprite_part(target, image, frame_at, off + x, 0, off, 999, middle + off - 6, 0 - off / 2, k, k, tint, alpha); };
            if (!below)
                right();
            assets.draw_sprite_part(target, image, frame_at, off + x, 0, off, 999, middle - off + 6, 0 - off / 2, -k, k, tint, alpha);
            if (below && !mirrored)
                right();
        };
        while (bcmp(i, part, 1))
            ++i;
        // The first is scaled to nothing. Below, from the front down: each pixel is worked out once.
        if (below) {
#if REGML_BLOCKSDS
            dsi_battle_behind(true);
            mirrored = dsi_battle_mirror(middle);
            for (int k = i - 1; k > 0; --k)
                strips(k);
            dsi_battle_behind(false);
#endif
        } else {
            for (int k = 1; k < i; ++k)
                strips(k);
        }
        vars["i"] = std::int32_t{i};
        *cv.x = x + bv(s[6]);
        if (bcmp(bv(cv.x), 800, 6))
            *cv.x = bv(cv.x) - 800;
        if (bcmp(bv(cv.x), 0, 1))
            *cv.x = bv(cv.x) + 800;
        native_geometry_write(*self);
        native_add_int(*s[5], 1);
        balpha(1);
        return true;
    }
    EngineRefCache battle_refs[4];
    // Glyde's stars: two turned copies fading in turn, growing.
    [[gnu::noinline]] bool battle_glydeshot(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "aa"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"siner", "aa"};
        Value **const s = bvars(*self, names);
        const auto turn = native_global_number("turntimer");
        if (!s || !blook(cv) || !turn)
            return false;
        native_add_int(*s[0], 1);
        const double angle = bv(cv.image_angle) + bv(s[1]);
        *cv.image_angle = angle;
        const double wave = std::sin(bv(s[0]) / 3), x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale), ys = bv(cv.image_yscale);
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        Canvas &target = builtin_prologue();
        const auto draw = [&](int frame_at, double turned, double alpha) {
#if REGML_DSI
            if (alpha <= 0.03)
                return;
#endif
            bsprite(target, 259, frame_at, x, y, xs, ys, turned, blend, alpha);
        };
        draw(0, angle, 0.7 + wave);
        draw(1, angle + 45, -wave + 0.7);
        if (bcmp(xs, 3, 1)) {
            *cv.image_xscale = xs + 0.05;
            *cv.image_yscale = ys + 0.05;
        }
        native_geometry_write(*self);
        if (bcmp(y, 500, 6))
            bdestroy(self);
        if (bcmp(*turn, 2, 1))
            bdestroy(self);
        return true;
    }
    std::optional<double> native_global_number(std::string_view name) const {
        const auto found = globals.find(name);
        if (found == globals.end() || !native_plain(found->second))
            return std::nullopt;
        return value_number(found->second);
    }
    // The last boss's stars: the trail behind each one.
    [[gnu::noinline]] bool battle_ultimatrail(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("xprev", "yprev"))
            return false;
        auto &cv = self->ensure_cached_vars();
        ArrayPtr *const xp = barray(*self, "xprev", 13), *const yp = barray(*self, "yprev", 13);
        if (!xp || !yp || !blook(cv))
            return false;
        bown(xp);
        bown(yp);
        std::array<double, 13> px, py;
        for (int i = 12; i > 0; --i) {
            Value &tx = *(*xp)->elements.find(i), &ty = *(*yp)->elements.find(i);
            tx = *(*xp)->elements.find(i - 1);
            ty = *(*yp)->elements.find(i - 1);
            px[static_cast<std::size_t>(i)] = value_number(tx);
            py[static_cast<std::size_t>(i)] = value_number(ty);
        }
        *(*xp)->elements.find(0) = *cv.x;
        *(*yp)->elements.find(0) = *cv.y;
        bcolor(static_cast<unsigned>(bv(cv.image_blend)));
        Canvas &target = builtin_prologue();
        assets.draw_line(target, px[10], py[10], px[12], py[12], 2);
        assets.draw_line(target, px[8], py[8], px[10], py[10], 4);
        assets.draw_line(target, px[4], py[4], px[8], py[8], 6);
        assets.draw_line(target, bv(cv.x), bv(cv.y), px[4], py[4], 8);
        return true;
    }
    [[gnu::noinline]] bool battle_ultimabullet_step(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("hh", "vv", "side", "huer", "trail"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"side", "huer", "trail", "hh", "vv"};
        Value **const s = var_slots(*self, names);
        const InstancePtr aim = bfirst(574, self);
        if (!bplain({s[0], s[1], s[2], cv.x, cv.y, cv.hspeed, cv.vspeed, cv.speed, cv.direction}) || !aim)
            return false;
        auto &to = aim->ensure_cached_vars();
        const InstancePtr tail = bfirst(number(*s[2]), self);
        if (!bplain({to.x, to.y}) || !tail)
            return false;
        const double side = bv(s[0]);
        double hh = (bv(to.x) - bv(cv.x)) / 20, vv = (bv(to.y) - bv(cv.y)) / 20;
        hh = std::clamp(hh, -1.0, 1.0);
        if (bcmp(side, 0, 3) && bcmp(hh, 0, 1))
            hh = 0;
        if (bcmp(side, 1, 3) && bcmp(hh, 0, 6))
            hh = 0;
        vv = std::clamp(vv, -1.0, 1.0);
        if (bcmp(vv, 0, 6))
            vv = 0;
        if (!s[3])
            s[3] = &vars["hh"];
        if (!s[4])
            s[4] = &vars["vv"];
        *s[3] = hh;
        *s[4] = vv;
        motion_written(*self);
        *cv.hspeed = bv(cv.hspeed) + hh;
        const double v = bv(cv.vspeed) + vv;
        if (v == 0 && bv(cv.hspeed) == 0)
            bvelocity(cv);
        motion_written(*self);
        *cv.vspeed = v;
        bvelocity(cv);
        if (bcmp(bv(cv.speed), 22, 6)) {
            *cv.speed = std::int32_t{22};
            motion_written(*self);
            bturn(cv);
        }
        *cv.image_angle = *cv.direction;
        native_add_int(*s[1], 20);
        const Value blend{bhsv(bv(s[1]), 60, 255)};
        *cv.image_blend = blend;
        *tail->ensure_cached_vars().image_blend = blend;
        native_geometry_write(*self);
        return true;
    }
    [[gnu::noinline]] bool battle_ultimabullet_end(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("side", "trail"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"side", "trail"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y}))
            return false;
        const InstancePtr tail = bfirst(number(*s[1]), self);
        if (!tail)
            return false;
        const double side = bv(s[0]), x = bv(cv.x);
        const bool right = bcmp(side, 0, 3) && bcmp(x, 680, 5), left = bcmp(side, 1, 3) && bcmp(x, -40, 1);
        if (right || left) {
            ArrayPtr *const xp = barray(*tail, "xprev", 13);
            if (!xp)
                return false;
            const double last = value_number(*(*xp)->elements.find(12));
            if (right ? bcmp(last, 640, 5) : bcmp(last, 0, 1)) {
                bdestroy(self);
                return true;
            }
        }
        auto &tv = tail->ensure_cached_vars();
        *tv.x = *cv.x;
        *tv.y = *cv.y;
        native_geometry_write(*tail);
        return true;
    }
    // Bodies: a handful of sprites swaying on sines of siner.
    [[gnu::noinline]] bool battle_moldessa(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "f_siner", "facego", "pause", "face"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 4> names{"siner", "f_siner", "facego", "pause"};
        Value **const s = bvars(*self, names);
        ArrayPtr *const face = barray(*self, "face", 3);
        if (!s || !face || !bplain({cv.x, cv.y}) || !bcmp(bv(s[3]), 0, 3))
            return false;
        std::array<double, 3> look;
        for (int k = 0; k < 3; ++k)
            if ((look[static_cast<std::size_t>(k)] = value_number(*(*face)->elements.find(k))) < 0)
                return false;
        native_add_int(*s[0], 1);
        if (bcmp(bv(s[2]), 1, 3))
            native_add_int(*s[1], 1);
        const double x = bv(cv.x), y = bv(cv.y), t = bv(s[0]), f = bv(s[1]);
        const double s7 = std::sin(t / 7), s6 = std::sin(t / 6), c6 = std::cos(t / 6);
        Canvas &target = builtin_prologue();
        bsprite(target, 855, 0, x, y + 114, 2 + s7 * 0.1, 2 - s7 * 0.1);
        static constexpr std::array<int, 3> lag{0, 36, 65};
        for (std::size_t k = 0; k < 3; ++k) {
            const double at = (f + lag[k]) / 16;
            bsprite(target, 854, look[k], x + std::sin(at) * 13 + s6, y + 56 + std::cos(at) * 18 + c6, 2, 2,
                    f * 3 + (k ? 180 : 0) + s6 * 4);
        }
        bsprite(target, 856, 0, x, y - 4 + s7 * 2, 2, 2);
        bsprite(target, 857, 0, x - 12, y, 2, 2, -5 + s7 * 5);
        bsprite(target, 857, 0, x + 14, y, -2, 2, 5 - s7 * 5);
        return true;
    }
    [[gnu::noinline]] bool battle_barabody(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "arm1", "arm2", "hand", "pantsy", "shoesy", "armory", "heady", "hand1pic", "hand2pic",
                                 "bodypic", "headpic", "pause", "shaker"))
            return false;
        auto &cv = self->ensure_cached_vars();
        std::array<double, 13> n;
        static constexpr std::array<const char *, 13> names{"arm1", "arm2", "hand", "pantsy", "shoesy", "armory", "heady",
                                                            "hand1pic", "hand2pic", "bodypic", "headpic", "pause", "shaker"};
        for (std::size_t k = 0; k < names.size(); ++k) {
            const auto found = self->vars.find(names[k]);
            if (found == self->vars.end() || !native_plain(found->second))
                return false;
            n[k] = value_number(found->second);
        }
        const auto siner = self->vars.find("siner");
        const double pause = n[11];
        if (siner == self->vars.end() || !bplain({&siner->second, cv.x}) || bcmp(pause, 1, 3))
            return false;
        const double x = bv(cv.x), t = value_number(siner->second) / 4, a = std::sin(t), c = std::cos(t);
        Canvas &target = builtin_prologue();
        bsprite(target, 376, 0, x + 110, n[0] + a * 3, 2, 2);
        bsprite(target, 376, 0, x + 120, n[1] + c * 2, 2, 2);
        bsprite(target, static_cast<int>(n[8]), 0, x + 140, n[2] + c * 4 + 16, 2, 2, a * 4 - 30);
        bsprite(target, 376, 0, x - 10, n[0] + a * 3, 2, 2);
        bsprite(target, 376, 0, x - 20, n[1] + c * 2, 2, 2);
        bsprite(target, static_cast<int>(n[7]), 0, x - 10, n[2] + c * 4 + 16, 2, 2, a * 4);
        bsprite(target, 389, 0, x + 64, n[3] + a, 2 + a * 0.05, 2 - a * 0.05);
        bsprite(target, 382, 0, x + 64, n[4], 2 + a * 0.1, 2 - a * 0.05);
        bsprite(target, static_cast<int>(n[9]), 0, x, n[5] + a * 2, 2, 2);
        bsprite(target, static_cast<int>(n[10]), 0, x, n[6] + a * 4, 2, 2);
        if (bcmp(pause, 0, 3)) {
            native_add_int(siner->second, 1);
            if (bcmp(n[12], 0, 6)) {
                siner->second = value_number(siner->second) + 0.5;
                *cv.x = x + std::sin(value_number(siner->second) / 2);
                native_geometry_write(*self);
            }
        }
        return true;
    }
    [[gnu::noinline]] bool battle_parsnik(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "timer", "pause"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"siner", "timer", "pause"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y}) || !bcmp(bv(s[2]), 0, 3) || !(bv(s[0]) >= 0))
            return false;
        native_add_int(*s[0], 1);
        native_add_int(*s[1], 1);
        const double x = bv(cv.x), y = bv(cv.y), n = bv(s[0]), t = n / 5, wave = std::sin(t), late = std::sin(2 + t),
                     mid = std::sin(1.5 + t);
        Canvas &target = builtin_prologue();
        bsprite(target, 847, 0, x + 14, y + 24 + mid * 2, 2, 2);
        bsprite(target, 848, std::floor(n / 6), x + 32, y + 52 + wave * 1.5, 2, 2, wave * 6);
        bsprite(target, 852, std::floor((n + 8) / 6), x + 74, y + 52 + late * 1.5, 2, 2, -late * 6);
        bsprite(target, 849, std::floor((n + 2) / 5.5), x + 38, y + 46 + std::sin(0.5 + t) * 1.5, 2, 2, wave * 2);
        bsprite(target, 851, std::floor((n + 6) / 5.5), x + 60, y + 46 + mid * 1.5, 2, 2, -wave * 2);
        bsprite(target, 850, std::floor((n + 4) / 5), x + 52, y + 50 + std::sin(1 + t) * 1.5, 2, 2);
        bsprite(target, 846, std::floor(n / 12), x + 24, y + 46, 2, 2);
        return true;
    }
    [[gnu::noinline]] bool battle_astigmatism(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "anim", "anim2", "sfactor", "pause"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"siner", "anim", "anim2", "sfactor", "pause"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y}) || bcmp(bv(s[4]), 1, 3) || !(bv(s[2]) >= 0))
            return false;
        native_add_int(*s[1], 1);
        if (bcmp(bv(s[1]), 250, 6)) {
            if (bcmp(bv(s[3]), 1, 1))
                *s[3] = bv(s[3]) + 0.05;
            native_add_int(*s[0], 1);
        }
        if (bcmp(bv(s[1]), 140, 6) && bcmp(bv(s[1]), 180, 1)) {
            native_add_int(*s[2], 1);
            if (bcmp(bv(s[2]), 18, 6))
                *s[1] = std::int32_t{200};
        }
        if (bcmp(bv(s[1]), 220, 6) && bcmp(bv(s[1]), 280, 1)) {
            native_add_int(*s[2], 1);
            if (bcmp(bv(s[2]), 33, 5))
                *s[1] = std::int32_t{300};
        }
        if (bcmp(bv(s[1]), 480, 6)) {
            if (bcmp(bv(s[3]), 0, 6))
                *s[3] = bv(s[3]) - 0.07;
            native_add_int(*s[2], -1);
            if (bcmp(bv(s[2]), 0, 2)) {
                *s[3] = std::int32_t{0};
                *s[2] = std::int32_t{0};
                *s[1] = std::int32_t{0};
            }
        }
        const double x = bv(cv.x), y = bv(cv.y), t = bv(s[0]) / 6, a = std::sin(t), c = std::cos(t), k = bv(s[3]),
                     look = bv(s[2]) / 3;
        Canvas &target = builtin_prologue();
        bsprite(target, 499, look, x + 8 + a * 2 * k, y + 64 + c * 2 * k, 2, 1.8 + c * 0.2 * k);
        bsprite(target, 498, look, x + 30 + c * 2 * k, y + 84 + a * 2 * k, 2, 1.8 + a * 0.2 * k);
        bsprite(target, 499, look, x + 92 - a * 2 * k, y + 64 - c * 2 * k, -2, 1.9 - c * 0.2 * k);
        bsprite(target, 498, look, x + 70 - c * 2 * k, y + 84 - a * 2 * k, -2, 1.8 - a * 0.2 * k);
        bsprite(target, 500, look, x, y, 2, 2);
        return true;
    }
    [[gnu::noinline]] bool battle_pyrope(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "hurt", "rotto", "nowy", "i"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"siner", "hurt", "rotto", "nowy", "i"};
        Value **const s = var_slots(*self, names);
        if (!bplain({s[0], s[1], cv.x, cv.y}) || !bcmp(bv(s[1]), 0, 3) || !(bv(s[0]) >= 0))
            return false;
        for (std::size_t k = 2; k < 5; ++k)
            if (!s[k])
                s[k] = &self->vars[names[k]];
        *s[2] = std::int32_t{0};
        native_add_int(*s[0], 1);
        const double x = bv(cv.x), n = bv(s[0]), swing = std::fabs(std::sin(n / 14) * 20), lean = std::fabs(std::sin(n / 14) * 40);
        double nowy = bv(cv.y) + 120;
        Canvas &target = builtin_prologue();
        bsprite(target, 416, 0, x + 38, nowy - swing, 2, 2, lean);
        bsprite(target, 415, 0, x + 60, nowy - swing, 2, 2, -lean);
        nowy -= 20 + swing;
        for (int i = 5; i > -1; --i) {
            bsprite(target, 419, i, x, nowy, 2, 2);
            nowy -= 12;
            nowy -= std::fabs(std::sin((n - i) / 14) * 6);
        }
        *s[3] = nowy;
        *s[4] = std::int32_t{-1};
        bsprite(target, 417, n / 10, x + 50, nowy - 30, 2, 2, std::sin(n / 6) * 4);
        return true;
    }
    [[gnu::noinline]] bool battle_afterimage(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("hue", "mycolor"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"hue", "mycolor"};
        Value **const s = var_slots(*self, names);
        if (!bplain({s[0]}) || !blook(cv))
            return false;
        const double alpha = bv(cv.image_alpha) - 0.02;
        *cv.image_alpha = alpha;
        native_add_int(*s[0], 9);
        const std::int32_t color = bhsv(bv(s[0]), 255, 250);
        if (!s[1])
            s[1] = &self->vars["mycolor"];
        *s[1] = color;
        bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x), bv(cv.y), 2, 2, 0,
                static_cast<unsigned>(color), alpha);
        if (bcmp(alpha, 0.06, 1))
            bdestroy(self);
        return true;
    }
    // Bullets.
    [[gnu::noinline]] bool battle_bordercross(const InstancePtr &self, std::span<const Value> arguments) {
        auto &cv = self->ensure_cached_vars();
        std::array<double, 4> box;
        if (arguments.empty() || !bplain({&arguments[0], cv.x, cv.y, cv.hspeed, cv.vspeed}) || !bborder(box))
            return false;
        const double far = value_number(arguments[0]), x = bv(cv.x), y = bv(cv.y), h = bv(cv.hspeed), v = bv(cv.vspeed);
        const int times = (bcmp(h, 0, 1) && bcmp(x, box[0] - far, 1)) + (bcmp(h, 0, 6) && bcmp(x, box[1] + far, 6)) +
                          (bcmp(v, 0, 1) && bcmp(y, box[2] - far, 1)) + (bcmp(v, 0, 6) && bcmp(y, box[3] + far, 6));
        for (int k = 0; k < times; ++k)
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_clawbullet(const InstancePtr &self) {
        if (battle_bordercross_code < 0 || REGML_ENGINE_HAS_ANY("rotdir"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 1> names{"rotdir"};
        Value **const s = bvars(*self, names);
        std::array<double, 4> box;
        if (!s || !blook(cv) || !bplain({cv.direction, cv.speed}) || !bborder(box))
            return false;
        const double rot = bv(s[0]), direction = bv(cv.direction), alpha = bv(cv.image_alpha);
        *cv.image_angle = direction + rot * 2;
        native_geometry_write(*self);
        bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x), bv(cv.y), 1, 1,
                bv(cv.image_angle), 0xffffff, alpha);
        *cv.direction = direction + rot;
        motion_written(*self);
        bturn(cv);
        const std::array<Value, 1> far{Value{std::int32_t{12}}};
        battle_bordercross(self, far);
        *cv.image_alpha = alpha + 0.1;
        return true;
    }
    [[gnu::noinline]] bool battle_butterfly(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "sineradd", "siner2", "s2factor", "initx", "inity", "sinerfactor"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 7> names{"siner", "sineradd", "siner2", "s2factor", "initx", "inity", "sinerfactor"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y}))
            return false;
        *s[0] = badd(*s[0], *s[1]);
        *s[2] = badd(*s[2], *s[3]);
        const double rad = bv(s[0]) * 3.141592653589793 / 180, factor = bv(s[6]), t = bv(s[2]) / 12;
        *cv.x = bv(s[4]) + std::sin(rad) * factor + std::sin(t) * 14;
        *cv.y = bv(s[5]) + std::cos(rad) * factor + std::cos(t) * 14;
        *cv.image_angle = *s[0];
        *s[6] = factor - std::sin(bv(s[2]) / 6) * 1.2;
        native_geometry_write(*self);
        return true;
    }
    [[gnu::noinline]] bool battle_handlightning(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("timer", "siner", "type"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"timer", "siner", "type"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.image_alpha, cv.image_angle, cv.image_xscale, cv.image_yscale}))
            return false;
        double alpha = bv(cv.image_alpha) + 0.3;
        native_add_int(*s[0], 1);
        native_add_int(*s[1], 1);
        const bool late = bcmp(bv(s[0]), 5, 6);
        if (late)
            alpha -= 0.5;
        *cv.image_alpha = alpha;
        const double type = bv(s[2]);
        const std::int32_t blend = bhsv(bv(s[1]) * 8, 150, 255);
        if (late && bcmp(alpha, 0, 1))
            bdestroy(self);
        *cv.image_blend = blend;
        if (bcmp(type, 0, 3)) {
            native_add_int(*cv.image_angle, 12);
            *cv.image_xscale = bv(cv.image_xscale) + 0.1;
            *cv.image_yscale = bv(cv.image_yscale) + 0.1;
            native_geometry_write(*self);
        }
        if (bcmp(type, 1, 3)) {
            *cv.image_xscale = bv(cv.image_xscale) + 0.1;
            native_geometry_write(*self);
        }
        return true;
    }
    // if (the heart is in this one's box) event_user(which)
    [[gnu::noinline]] bool battle_amalgam_end(const InstancePtr &self) {
        const auto turn = native_global_number("turntimer");
        if (!turn)
            return false;
        if (native_touches_heart(self))
            bevent(self, 6);
        const auto after = native_global_number("turntimer");
        if (after && bcmp(*after, 0, 2)) {
            globals["turntimer"] = std::int32_t{-1};
            globals["mnfight"] = std::int32_t{3};
            bdestroy(self);
        }
        return true;
    }
    [[gnu::noinline]] bool battle_genericfire(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("negaspeed", "speed"))
            return false;
        static constexpr std::array<const char *, 1> names{"negaspeed"};
        Value **s = bvars(*self, names);
        if (!s || !bplain({self->ensure_cached_vars().speed, self->ensure_cached_vars().direction}))
            return false;
        if (native_touches_heart(self)) {
            bevent(self, 0);
            s = bvars(*self, names);
            if (!s)
                return true;
        }
        auto &cv = self->ensure_cached_vars();
        motion_written(*self);
        *cv.speed = bv(cv.speed) - bv(s[0]);
        bturn(cv);
        return true;
    }
    [[gnu::noinline]] bool battle_turn_end(const InstancePtr &self) {
        const auto turn = native_global_number("turntimer");
        if (!turn)
            return false;
        if (bcmp(*turn, 0, 1))
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_dummybullet(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("part", "side", "remdir", "angel"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 4> names{"part", "side", "remdir", "angel"};
        Value **const s = var_slots(*self, names);
        std::array<double, 4> box;
        if (!bplain({s[0], s[1], cv.x, cv.y, cv.direction, cv.speed}) || !bborder(box))
            return false;
        if (!bcmp(bv(s[0]), 1, 1))
            return true;
        const InstancePtr aim = bfirst(744, self);
        if (!aim)
            return false;
        auto &to = aim->ensure_cached_vars();
        if (!bplain({to.x, to.y}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), side = bv(s[1]);
        const Value back = *cv.direction;
        // move_towards_point(heart.x + 2, heart.y + 2, 3), then the old direction again.
        const double angel = gml_direction(y - (bv(to.y) + 2), bv(to.x) + 2 - x);
        if (!s[2])
            s[2] = &vars["remdir"];
        if (!s[3])
            s[3] = &vars["angel"];
        *s[2] = back;
        *s[3] = angel;
        motion_written(*self);
        *cv.speed = std::int32_t{3};
        *cv.direction = back;
        bturn(cv);
        const bool out[4] = {bcmp(x, box[0] + 4, 6), bcmp(x, box[1] - 22, 1), bcmp(y, box[2] + 4, 6), bcmp(y, box[3] - 22, 1)};
        for (int k = 0; k < 4; ++k)
            if (bcmp(side, k, 3) && out[k]) {
                bevent(self, 1);
                break;
            }
        return true;
    }
    [[gnu::noinline]] bool battle_astigbullet(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "asiner", "av", "kid", "kid2", "factor1", "factor2", "off"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"siner", "asiner", "av", "kid", "kid2", "factor1", "factor2", "off"};
        Value **const s = bvars(*self, names);
        std::array<double, 4> box;
        if (!s || !bplain({cv.x, cv.y, cv.image_alpha}) || !bborder(box))
            return false;
        native_add_int(*s[0], 1);
        const double x = bv(cv.x), y = bv(cv.y) + std::cos(bv(s[0]) / 3) * 0.6;
        *cv.y = y;
        native_geometry_write(*self);
        *s[1] = badd(*s[1], *s[2]);
        const double t = bv(s[1]) / 16, a = std::sin(t), c = std::cos(t);
        for (int k = 0; k < 2; ++k) {
            const InstancePtr keep = bfirst(number(*s[3 + k]), self);
            if (!keep)
                continue;
            auto &kv = keep->ensure_cached_vars();
            const double reach = bv(s[5 + k]);
            *kv.x = (k == 0 ? -2 + x : x) + a * reach;
            *kv.y = y + c * reach;
            native_geometry_write(*keep);
        }
        int gone = bcmp(x, 0, 1) ? 1 : 0;
        double alpha = bv(cv.image_alpha);
        if (bcmp(alpha, 1, 1) && bcmp(bv(s[7]), 0, 3))
            alpha += 0.1;
        if (bcmp(x, box[0] - 30, 1))
            *s[7] = std::int32_t{1};
        const bool off = bcmp(bv(s[7]), 1, 3);
        if (off)
            alpha -= 0.05;
        *cv.image_alpha = alpha;
        if (bcmp(alpha, 0.1, 1) && off)
            ++gone;
        while (gone-- > 0)
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_blockbullet(const InstancePtr &self) {
        auto &cv = self->ensure_cached_vars();
        if (!blook(cv) || !bplain({cv.hspeed, cv.vspeed}))
            return false;
        const double h = bv(cv.hspeed), v = bv(cv.vspeed);
        Canvas &target = builtin_prologue();
        const auto draw = [&](int sprite) {
            bsprite(target, sprite, bv(cv.image_index), bv(cv.x), bv(cv.y), 1, 1, 0, 0xffffff, bv(cv.image_alpha));
        };
        if (bcmp(h, 0, 6))
            draw(152);
        if (bcmp(h, 0, 1))
            draw(153);
        if (bcmp(v, 0, 6))
            draw(155);
        if (bcmp(v, 0, 1))
            draw(154);
        return true;
    }
    // Strange tangles: thirty random lines, chosen every few frames.
    [[gnu::noinline]] bool battle_tangle_alarm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("active", "i", "x1", "x2", "y1", "y2", "w", "h"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        const auto w_at = vars.find("w"), h_at = vars.find("h");
        if (w_at == vars.end() || h_at == vars.end() || !bplain({&w_at->second, &h_at->second, cv.x, cv.y}))
            return false;
        const double w = value_number(w_at->second), h = value_number(h_at->second), x = bv(cv.x), y = bv(cv.y);
        vars["active"] = std::int32_t{1};
        std::array<Value *, 4> list{&vars["x1"], &vars["x2"], &vars["y1"], &vars["y2"]};
        for (int i = 0; i < 30; ++i)
            for (std::size_t k = 0; k < 4; ++k) {
                const double base = k < 2 ? x : y, size = k < 2 ? w : h;
                const double more = canonical_double(random) * size, less = canonical_double(random) * size;
                native_array_write(*list[k], i, base + more - less);
            }
        vars["i"] = std::int32_t{30};
        vars["alarm[0]"] = std::int32_t{4};
        return true;
    }
    [[gnu::noinline]] bool battle_insanesq(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("no", "targetx", "targety", "w", "h"))
            return false;
        static constexpr std::array<const char *, 5> names{"no", "targetx", "targety", "w", "h"};
        Value **const s = bvars(*self, names);
        if (!s || !(bv(s[0]) < 10000))
            return false;
        const int count = static_cast<int>(bv(s[0]));
        if (count != bv(s[0]))
            return false;
        const double x = bv(s[1]), y = bv(s[2]), w = bv(s[3]), h = bv(s[4]);
        for (int k = 0; k < count * 2; ++k) {
            // A call's arguments are worked out from the last to the first.
            const double y2 = y + canonical_double(random) * h, x2 = x + canonical_double(random) * w,
                         y1 = y + canonical_double(random) * h, x1 = x + canonical_double(random) * w;
            bcolor(k & 1 ? 0 : 16777215);
            native_ossafe_fill(builtin_prologue(), x1, y1, x2, y2);
        }
        return true;
    }
    [[gnu::noinline]] bool battle_shocker(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("dirface", "diramt", "imax", "i"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        const InstancePtr aim = bfirst(744, self);
        if (!aim || !bplain({cv.x, cv.y}))
            return false;
        auto &to = aim->ensure_cached_vars();
        if (!bplain({to.x, to.y}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), hx = bv(to.x), hy = bv(to.y), tx = hx + 5, ty = hy + 5;
        const double face = gml_direction(y - ty, tx - x), reach = gml_length(tx - x, ty - y);
        const double rad = face * 3.141592653589793 / 180, dx = reach * std::cos(rad), dy = -reach * std::sin(rad);
        Canvas &target = builtin_prologue();
        for (int i = 0; i < 20; ++i) {
            const double part = i / 20.0;
            const double py = y + dy * part + canonical_double(random) * 12, px = x + dx * part + canonical_double(random) * 12;
            bsprite(target, 369, canonical_double(random) * 10, px, py, 1, 1, face);
        }
        assets.draw_sprite(target, 368, canonical_double(random) * 5, hx - 5, hy - 5, 1, 1, 0, 0xffffff, draw_alpha);
        *to.x = hx + (canonical_double(random) * 2 - 1); // the heart shakes
        *to.y = hy + (canonical_double(random) * 2 - 1);
        native_geometry_write(*aim);
        vars["dirface"] = face;
        vars["diramt"] = reach;
        vars["imax"] = std::int32_t{20};
        vars["i"] = std::int32_t{20};
        return true;
    }
    // draw_self_border_ext(xscale, yscale, color, alpha): the sprite cut to the battle box.
    struct BCut {
        double l = 0, t = 0, w = 0, h = 0;
        bool shown = false;
    };
    BCut bcut(const InstancePtr &self, const Instance::CachedVars &cv, const std::array<double, 4> &box, int outside, bool *fresh = nullptr) {
        BCut c;
        const double x = bv(cv.x), y = bv(cv.y);
        c.w = bsprite_width(cv);
        c.h = bsprite_height(cv);
        const double ll = box[0] - x + 1, tt = box[2] - y + 1, ww = x + c.w - box[1] + outside, hh = y + c.h - box[3] + outside;
        if (bcmp(ll, 0, 6))
            c.l = ll;
        if (bcmp(tt, 0, 6))
            c.t = tt;
        if (bcmp(ww, 0, 6))
            c.w -= ww;
        if (bcmp(hh, 0, 6))
            c.h -= hh;
        c.w = std::nearbyint(c.w);
        c.h = std::nearbyint(c.h);
        c.l = std::nearbyint(c.l);
        c.t = std::nearbyint(c.t);
        static constexpr std::array<const char *, 8> names{"l", "t", "w", "h", "ll", "tt", "ww", "hh"};
        const std::array<double, 8> values{c.l, c.t, c.w, c.h, ll, tt, ww, hh};
        Value **const slot = var_slots(*self, names);
        if (fresh)
            *fresh = !slot[0];
        for (std::size_t k = 0; k < names.size(); ++k) {
            if (!slot[k])
                slot[k] = &self->vars[names[k]];
            *slot[k] = values[k];
        }
        c.shown = bcmp(c.w, 0, 6) && bcmp(c.h, 0, 6) && bcmp(c.l, c.w, 1) && bcmp(c.t, c.h, 1);
        return c;
    }
    // A bullet's Draw that is only draw_self_border(), and that script: draw_self_border_true(0, 0).
    [[gnu::noinline]] bool battle_border_self(const InstancePtr &self) {
        const Value none{std::int32_t{0}};
        return native_border_code >= 0 && native_border_cut(self, none, none);
    }
    bool battle_border_script(const InstancePtr &self, std::span<const Value>) { return battle_border_self(self); }
    // Mad Dummy: his four parts swinging (the other modes, falling apart and coming together, run
    // the bytecode).
    [[gnu::noinline]] bool battle_maddummy(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("mode", "rotter", "speedmod", "rotmod", "rot"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"mode", "rotter", "speedmod", "rotmod", "rot"};
        Value **const s = var_slots(*self, names);
        const auto face = native_global_number("faceemotion");
        if (!bplain({s[0], s[1], s[2], s[3], cv.x, cv.y, cv.image_index}) || !face || *face < 0 || bv(cv.image_index) < 0 ||
            !bcmp(bv(s[0]), 0, 3))
            return false;
        const double rotter = bv(s[1]) + 1 + bv(s[2]) / 2, rot = std::sin(rotter / 6) * 30 * bv(s[3]);
        *s[1] = rotter;
        if (!s[4])
            s[4] = &self->vars["rot"];
        *s[4] = rot;
        Canvas &target = builtin_prologue();
        const double x = bv(cv.x), y = bv(cv.y), look = bv(cv.image_index);
        bsprite(target, 296, look, x + 5, y + 75, 2, 2, -rot);
        bsprite(target, 295, look, x, y + 35 + rot / 4, 2, 2, rot / 2);
        bsprite(target, 294, look, x + 5, y + 65, 2, 2, rot / 3);
        bsprite(target, 293, *face, x - rot / 3, y + rot / 3, 2, 2, rot);
        return true;
    }
    // The battle box's four sides at rest, most of every battle: the box is where it should be, and
    // the script leaves each side as it was. While it moves the bytecode runs.
    enum class BSide { left, right, up, down };
    template <BSide side>
    [[gnu::noinline]] bool battle_side(const InstancePtr &self) {
        constexpr bool upright = side == BSide::left || side == BSide::right;
        if (REGML_ENGINE_HAS_ANY("instaborder", "size", "instant"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"instaborder", "size", "instant"};
        Value **const s = var_slots(*self, names);
        std::array<double, 4> box;
        if (!bplain({s[0], cv.x, cv.y, cv.image_xscale, cv.image_yscale}) || !bborder(box) || bcmp(bv(s[0]), 1, 3))
            return false;
        // At rest to the last bit: a side a hair off is moved by the bytecode.
        const double x = bv(cv.x), y = bv(cv.y);
        if (x != box[side == BSide::right ? 1 : 0] || y != box[side == BSide::up ? 2 : 3])
            return false;
        if constexpr (upright) {
            const InstancePtr up = bfirst(760, self), down = bfirst(762, self);
            if (!up || !down)
                return false;
            auto &uv = up->ensure_cached_vars();
            auto &dv = down->ensure_cached_vars();
            if (!bplain({uv.y, dv.y}) || bv(dv.y) != y)
                return false;
            const double size = (box[2] - box[3]) / 5, tall = (bv(uv.y) - bv(dv.y)) / 5;
            if (!s[1])
                s[1] = &self->vars["size"];
            *s[1] = side == BSide::left ? std::nearbyint(size) : std::ceil(size);
            *cv.y = *dv.y;
            if (tall != bv(cv.image_yscale)) {
                *cv.image_yscale = tall;
                native_geometry_write(*self);
            } else
                *cv.image_yscale = tall;
        } else {
            double size = std::nearbyint((box[1] - box[0]) / 5);
            if (side == BSide::down)
                size += 1;
            if (bv(cv.image_xscale) != size)
                return false;
            if (side == BSide::up) {
                if (!s[2] || !native_plain(*s[2]) || bcmp(bv(s[2]), 1, 3))
                    return false;
            }
            if (!s[1])
                s[1] = &self->vars["size"];
            *s[1] = size;
        }
        return true;
    }
    // obj_time's Post-Draw: how many screen pixels a pixel of the game takes.
    [[gnu::noinline]] bool battle_window_scale(const InstancePtr &) {
        const auto flavor = native_global_number("osflavor");
        const auto scale = globals.find("window_scale");
        const Value *const surface = engine_ref(window_refs[0], "application_surface");
        if (!flavor || scale == globals.end() || !surface || !native_plain(*surface) || value_number(*surface) != 0 ||
            app_surface_id != 0 || engine_ref(window_refs[1], "window_width") || engine_ref(window_refs[2], "window_height"))
            return false;
        const double across = static_cast<double>(render_width) / canvas.logical_width(),
                     down = static_cast<double>(render_height) / canvas.logical_height();
        const double fit = std::min(across, down);
        scale->second = bcmp(*flavor, 4, 5) ? std::floor(fit) : fit;
        return true;
    }
    EngineRefCache window_refs[3];
    int battle_pressed_code = -1;
    // control_check and control_check_pressed: a cell of global.control_state or control_pressed.
    [[gnu::noinline]] bool battle_control_value(bool pressed_now, std::span<const Value> a, Value &result) {
        if (a.empty() || !std::holds_alternative<std::int32_t>(a[0]))
            return false;
        const int which = std::get<std::int32_t>(a[0]);
        if (which < 0 || which > 2) {
            result = std::int32_t{0};
            return true;
        }
        const auto at = globals.find(pressed_now ? "control_pressed" : "control_state");
        const Value *const cell = at == globals.end() ? nullptr : native_array_cell(at->second, which);
        if (!cell || !native_plain(*cell))
            return false;
        result = *cell;
        return true;
    }
    [[gnu::noinline]] bool battle_border_ext(const InstancePtr &self, std::span<const Value> a) {
        if (a.size() < 4 || REGML_ENGINE_HAS_ANY("l", "t", "w", "h", "ll", "tt", "ww", "hh"))
            return false;
        auto &cv = self->ensure_cached_vars();
        std::array<double, 4> box;
        if (!bplain({&a[0], &a[1], &a[2], &a[3]}) || value_number(a[2]) < 0 || !blook(cv) || !bborder(box))
            return false;
        const BCut c = bcut(self, cv, box, 1);
        if (c.shown)
            assets.draw_sprite_part(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), c.l, c.t,
                                    c.w - c.l, c.h - c.t, bv(cv.x) + c.l, bv(cv.y) + c.t, value_number(a[0]), value_number(a[1]),
                                    static_cast<unsigned>(value_number(a[2])), value_number(a[3]));
        return true;
    }
    // Papyrus's bones that hang from the top (upper) or stand on the bottom of the box.
    [[gnu::noinline]] bool battle_bone(const InstancePtr &self, bool upper) {
        if (REGML_ENGINE_HAS_ANY("l", "t", "w", "h", "ll", "tt", "ww", "hh", "blue", "drawn"))
            return false;
        auto &cv = self->ensure_cached_vars();
        const auto blue_at = self->vars.find("blue");
        std::array<double, 4> box;
        const InstancePtr heart = bfirst(744, self);
        const auto hurt = native_global_number("invc");
        if (blue_at == self->vars.end() || !native_plain(blue_at->second) || !blook(cv) || !bplain({cv.hspeed}) || !bborder(box) ||
            !heart || !hurt)
            return false;
        auto &hv = heart->ensure_cached_vars();
        if (!bplain({hv.x}))
            return false;
        const bool blue = bcmp(value_number(blue_at->second), 1, 3);
        const double x = bv(cv.x), y = bv(cv.y);
        const BCut c = bcut(self, cv, box, -1);
        if (c.shown) {
            if (blue)
                *cv.image_index = std::int32_t{1};
            Canvas &target = builtin_prologue();
            const double look = bv(cv.image_index);
            const int near = upper ? 123 : 124, far = upper ? 124 : 123;
            assets.draw_sprite_part(target, near, look, c.l, c.t, c.w - c.l, c.h - c.t, x + c.l, y + c.t, 1, 1, 0xffffff, draw_alpha);
            assets.draw_sprite_part(target, far, look, c.l, c.t, c.w - c.l, c.h - c.t, x + c.l, upper ? box[2] + 6 : box[3] - 10, 1, 1,
                                    0xffffff, draw_alpha);
        }
        if (bcmp(x, box[0] - 5, 6) && bcmp(x, box[1] - 4, 1)) {
            self->vars["drawn"] = std::int32_t{1};
            bcolor(blue ? 16754964 : 16777215);
            if (upper)
                native_ossafe_fill(builtin_prologue(), x + 3, y, x + 9, box[2] + 10);
            else
                native_ossafe_fill(builtin_prologue(), x + 3, y + 4, x + 9, box[3] - 6);
        }
        if (bcmp(std::fabs(x - bv(hv.x)), 15, 1) && bcmp(*hurt, 1, 1)) {
            const BHearts hearts = bhearts(self);
            if (upper ? bbox_hits(hearts, x + 3, y, x + 9, box[2] + 10) : bbox_hits(hearts, x + 3, y + 2, x + 9, box[3] - 2))
                bevent(self, 1);
        }
        const double x2 = bv(self->ensure_cached_vars().x), h = bv(self->ensure_cached_vars().hspeed);
        if (bcmp(x2, box[0] - 10, 1) && bcmp(h, 0, 1))
            bdestroy(self);
        if (bcmp(x2, box[1] + 10, 6) && bcmp(h, 0, 6))
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_topbone(const InstancePtr &self) { return battle_bone(self, true); }
    [[gnu::noinline]] bool battle_sizebone(const InstancePtr &self) { return battle_bone(self, false); }
    // Sans's waving bones (its user event 10, how much of the bone is inside the box, first).
    [[gnu::noinline]] bool battle_bonebul(const InstancePtr &self) {
        if (battle_bonecut_code < 0 ||
            REGML_ENGINE_HAS_ANY("siner", "z_h", "z_a", "z_b", "yinit", "type", "width", "le", "rc_cut", "rc_le", "ww1", "ww2"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"siner", "z_b", "z_a", "yinit", "type"};
        Value **const s = bvars(*self, names);
        std::array<double, 4> box;
        if (!s || !bplain({cv.x, cv.y, cv.hspeed}) || !bborder(box))
            return false;
        const double type = bv(s[4]);
        const bool up = bcmp(type, 0, 3), blue = bcmp(type, 1, 3), down = bcmp(type, 2, 3);
        native_add_int(*s[0], 1);
        const double z_h = std::sin(bv(s[0]) * bv(s[1])) * bv(s[2]), x = bv(cv.x), y = bv(s[3]) + z_h;
        vars["z_h"] = z_h;
        *cv.y = y;
        native_geometry_write(*self);
        if (up || blue || down) {
            double width = 0, le = 0, cut = 0, skip = 0;
            const double ww1 = box[1] - x, ww2 = x - (box[0] + 5);
            if (bcmp(ww1, 0, 6))
                width = ww1;
            if (bcmp(ww2, 0, 1)) {
                le = -ww2;
                width = 10 + ww2;
            }
            if (bcmp(width, 10, 6))
                width = 10;
            if (bcmp(width, 9, 1)) {
                cut = 8 - width;
                if (bcmp(cut, 1, 1))
                    cut = 0;
            }
            if (bcmp(le, 1, 6)) {
                skip = le - 2;
                cut = 0;
                if (bcmp(skip, 8, 6))
                    skip = 0;
            }
            vars["width"] = width;
            vars["le"] = le;
            vars["rc_cut"] = cut;
            vars["rc_le"] = skip;
            vars["ww1"] = ww1;
            vars["ww2"] = ww2;
            if (bcmp(width, 0, 6)) {
                const double left = x + 2 + skip, right = x + 8 - cut, top = down ? box[2] + 11 : y + 5,
                             bottom = down ? y : box[3] - 6;
                Canvas &target = builtin_prologue();
                unsigned tint = 0xffffff;
                double alpha = 1;
                if (down) {
                    alpha = draw_alpha;
                } else {
                    tint = blue ? 16754964u : 16777215u;
                    *cv.image_blend = static_cast<std::int32_t>(tint);
                }
                assets.draw_sprite_part(target, 681, 0, le, 0, width, 6, x + le, down ? box[2] + 6 : y, 1, 1, tint, alpha);
                bcolor(tint);
                native_ossafe_fill(builtin_prologue(), left, top, right, bottom);
                if (bbox_hits(bhearts(self), left, top, right, bottom))
                    bevent(self, 2);
                assets.draw_sprite_part(builtin_prologue(), 683, 0, le, 0, width, 6, x + le, down ? y : box[3] - 6, 1, 1, tint, alpha);
            }
        }
        const double h = bv(self->ensure_cached_vars().hspeed);
        if (bcmp(x, 0, 1) && bcmp(h, 0, 1))
            bdestroy(self);
        if (bcmp(x, 640, 6) && bcmp(h, 0, 6))
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_sunbullet(const InstancePtr &self) {
        if (battle_monstersum_code < 0 || REGML_ENGINE_HAS_ANY("sum", "size"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"size", "sum"};
        Value **const s = var_slots(*self, names);
        const auto base = globals.find("monster");
        if (base == globals.end() || !bplain({s[0], cv.direction, cv.speed}))
            return false;
        std::array<Value *, 3> monster;
        for (int k = 0; k < 3; ++k)
            if (!(monster[static_cast<std::size_t>(k)] = native_array_cell(base->second, k)) || !native_plain(*monster[static_cast<std::size_t>(k)]))
                return false;
        native_add_int(*cv.direction, -2);
        motion_written(*self);
        bturn(cv);
        if (!s[1])
            s[1] = &self->vars["sum"];
        *s[1] = badd(badd(*monster[0], *monster[1]), *monster[2]);
        const double size = bv(s[0]) + 0.025;
        *s[0] = size;
        *cv.image_xscale = size;
        *cv.image_yscale = size;
        native_geometry_write(*self);
        return true;
    }
    static Value *native_array_cell(Value &base, int k) {
        auto *array = std::get_if<ArrayPtr>(&base);
        if (!array || !*array)
            return nullptr;
        const auto length = (*array)->row_lengths.find(0);
        return length == (*array)->row_lengths.end() || k >= length->second ? nullptr : (*array)->elements.find(k);
    }

    // Finds many variables at once (var_slots keeps eight); false when one is missing or not a number.
    template <std::size_t N>
    static bool bfind(Instance &self, const std::array<const char *, N> &names, std::array<Value *, N> &out) {
        for (std::size_t k = 0; k < N; ++k) {
            const auto found = self.vars.find(names[k]);
            if (found == self.vars.end() || !native_plain(found->second))
                return false;
            out[k] = &found->second;
        }
        return true;
    }
    static bool bis(const Value *value, double number) { return std::fabs(bv(value) - number) < 1e-9; }
    std::optional<double> bflag(int k) {
        const auto base = globals.find("flag");
        const Value *const at = base == globals.end() ? nullptr : native_array_cell(base->second, k);
        if (!at || !native_plain(*at))
            return std::nullopt;
        return value_number(*at);
    }
    // string(value) of a whole number.
    static std::optional<std::string> bwhole(const Value &value) {
        const double number = value_number(value);
        if (!native_plain(value) || std::holds_alternative<bool>(value) || number != std::floor(number) || std::fabs(number) > 1e6)
            return std::nullopt;
        return std::to_string(static_cast<int>(number));
    }
    void bfont(int font) { native_set_font(Value{std::int32_t{font}}, InstancePtr{}, InstancePtr{}); }
    void btext(double x, double y, std::string_view text) {
        assets.draw_text(builtin_prologue(), draw_font, x, y, text, draw_color, draw_alpha, halign, valign);
    }
    // scr_binfowrite: the name, the level and the health, every frame of every battle.
    [[gnu::noinline]] bool battle_info(const InstancePtr &self, std::span<const Value>) {
        if (battle_name_code < 0 || battle_strlen_code < 0 || native_ossafe_code < 0 || REGML_ENGINE_HAS_ANY("hpwrite"))
            return false;
        const auto language = globals.find("language"), name = globals.find("charname"), lv = globals.find("lv"),
                   hp = globals.find("hp"), maxhp = globals.find("maxhp");
        const auto poison = bflag(271), broken = bflag(509);
        const auto os = engine.find("os_type");
        for (const auto &at : {language, name, lv, hp, maxhp})
            if (at == globals.end())
                return false;
        if (!poison || !broken || !bcmp(*poison, 0, 3) || !bcmp(*broken, 0, 3) || !value_is_string(language->second) ||
            value_string_view(language->second) == "ja" || !value_is_string(name->second) || os == engine.end() ||
            !native_plain(os->second) || value_number(os->second) != 0)
            return false;
        const std::string_view who = value_string_view(name->second);
        for (const char c : who)
            if (static_cast<unsigned char>(c) >= 0xE3) // the Japanese font's letters
                return false;
        const auto level = bwhole(lv->second), health = bwhole(hp->second), most = bwhole(maxhp->second);
        if (!level || !health || !most)
            return false;
        const double hp_n = value_number(hp->second), maxhp_n = value_number(maxhp->second);
        // The Spanish patch's has its own font, a line higher, and takes "LV" from its texts.
        const int font = battle_info_patched ? 20 : 7, line = battle_info_patched ? 394 : 400;
        std::string level_name = "   LV ";
        if (battle_info_patched) {
            const std::array<Value, 1> key{Value{std::string("custom_inbattle_level")}};
            const auto text = native_gettext_code >= 0 ? native_gettext(self, key) : std::nullopt;
            if (!text || !value_is_string(*text))
                return false;
            level_name = value_string_view(*text);
        }
        bcolor(16777215);
        bfont(font);
        btext(30, line, who);
        btext(30 + assets.text_width(draw_font, std::string(who)), line, level_name + *level);
        bcolor(255);
        native_ossafe_fill(builtin_prologue(), 275, 400, 275 + maxhp_n * 1.2, 420);
        bcolor(65535);
        native_ossafe_fill(builtin_prologue(), 275, 400, 275 + hp_n * 1.2, 420);
        bcolor(16777215);
        const std::string wrote = bcmp(hp_n, 0, 1) ? "0" : bcmp(hp_n, 10, 1) ? "0" + *health : *health;
        btext(290 + maxhp_n * 1.2, line, wrote + " / " + *most);
        if (Value &kept = self->vars["hpwrite"]; !value_is_string(kept) || value_string_view(kept) != wrote)
            kept = wrote;
        return true;
    }
    int battle_name_code = -1, battle_strlen_code = -1;
    bool battle_info_patched = false;
    // SCR_BORDERSETUP: the battle box of the turn, for the kinds of a fixed size.
    [[gnu::noinline]] bool battle_bordersetup(const InstancePtr &, std::span<const Value>) {
        const auto border = native_global_number("border");
        const auto base = globals.find("idealborder");
        if (!border || base == globals.end())
            return false;
        struct Box {
            std::int16_t kind, left, right, top, bottom;
        };
        static constexpr Box boxes[] = {
            {0, 32, 602, 250, 385},    {1, 217, 417, 180, 385},  {2, 217, 417, 125, 385},  {3, 237, 397, 250, 385},
            {4, 267, 367, 295, 385},   {5, 192, 442, 250, 385},  {6, 227, 407, 250, 385},  {7, 227, 407, 200, 385},
            {8, 202, 432, 290, 385},   {9, 132, 492, 250, 385},  {10, 147, 487, 200, 385}, {11, 32, 602, 330, 465},
            {17, 162, 472, 250, 385},  {18, 162, 472, 220, 385}, {20, 257, 547, 250, 385}, {21, 197, 437, 250, 385},
            {24, 235, 405, 250, 385},  {25, 235, 405, 160, 385}, {26, 295, 345, 250, 385}, {27, 270, 370, 250, 385},
            {28, 235, 405, 35, 385},   {29, 207, 427, 250, 385}, {30, 207, 427, 200, 385}, {31, 32, 602, 100, 385},
            {35, 132, 502, 250, 385},  {36, 240, 400, 225, 385}, {38, 270, 370, 285, 385}, {50, 192, 512, 250, 385},
            {52, 250, 390, 250, 320}};
        for (const auto &box : boxes) {
            if (*border != box.kind)
                continue;
            const std::array<std::int32_t, 4> sides{box.left, box.right, box.top, box.bottom};
            for (int k = 0; k < 4; ++k)
                native_array_write(base->second, k, Value{sides[static_cast<std::size_t>(k)]});
            return true;
        }
        return false;
    }
    // obj_time's Begin Step (the clock and the keys, every frame of the game), with no gamepad, no
    // debug keys, not quitting and not in the frames that look for a gamepad.
    [[gnu::noinline]] bool battle_time(const InstancePtr &self) {
        if (battle_control_code < 0 || battle_check_code < 0)
            return false;
        static constexpr std::array<const char *, 20> names{
            "started", "paused", "time", "jt", "j_ch", "up", "down", "left", "right", "try_up", "try_down", "try_left", "try_right",
            "idle", "canquit", "spec_rtimer", "quit", "debug_r", "h_skip", "idle_time"};
        enum { v_started, v_paused, v_time, v_jt, v_ch, v_up, v_down, v_left, v_right, v_tup, v_tdown, v_tleft, v_tright, v_idle,
               v_canquit, v_spec, v_quit, v_debug };
        std::array<Value *, 20> v;
        if (REGML_ENGINE_HAS_ANY("time", "up", "down", "left", "right", "idle") || !bfind(*self, names, v))
            return false;
        const auto flavor = native_global_number("osflavor"), debug = native_global_number("debug"), skip = bflag(28);
        if (!flavor || !debug || !skip || *flavor >= 4 || *flavor < 0 || bcmp(*debug, 1, 3) || !bcmp(bv(v[v_started]), 0, 6) ||
            !bcmp(bv(v[v_ch]), 0, 2) || held[27] || pressed[115] || self->object != 1575)
            return false;
        const bool counting = bcmp(*flavor, 2, 2);
        if (counting && (bis(v[v_jt], 0) || bis(v[v_jt], 4)))
            return false;
        const auto fresh_at = globals.find("control_new_state"), state_at = globals.find("control_state"),
                   pressed_at = globals.find("control_pressed");
        if (fresh_at == globals.end() || state_at == globals.end() || pressed_at == globals.end())
            return false;
        const std::array<bool, 3> now{held[90] || held[13], held[88] || held[16], held[67] || held[17]};
        std::array<bool, 3> before;
        for (int k = 0; k < 3; ++k) {
            const Value *const at = native_array_cell(state_at->second, k);
            if (!at || !native_plain(*at) || !native_array_cell(fresh_at->second, k) || !native_array_cell(pressed_at->second, k))
                return false;
            before[static_cast<std::size_t>(k)] = value_truthy(*at);
        }
        if (now[2] && bcmp(*skip, 1, 3))
            return false;
        static constexpr std::array<int, 4> keys{38, 40, 37, 39}; // up, down, left, right
        std::array<bool, 4> tries, on;
        bool busy = now[0] || now[1] || now[2];
        for (std::size_t k = 0; k < 4; ++k) {
            const auto key = static_cast<std::size_t>(keys[k]);
            tries[k] = (value_truthy(*v[v_tup + k]) || held[key]) && !released[key];
            on[k] = tries[k] && held[key];
            busy = busy || on[k];
        }
        const bool was_idle = value_truthy(*v[v_idle]);
        if (!busy && !was_idle) // notes the time
            return false;
        // From here on it happens.
        if (!value_truthy(*v[v_paused]))
            native_add_int(*v[v_time], 1);
        if (counting) {
            native_add_int(*v[v_jt], 1);
            if (bcmp(bv(v[v_jt]), 8, 5))
                *v[v_jt] = std::int32_t{0};
        }
        for (int k = 0; k < 3; ++k) {
            const bool is = now[static_cast<std::size_t>(k)], was = before[static_cast<std::size_t>(k)];
            const auto set = [&](Value &array, bool value) {
                const Value &old = *native_array_cell(array, k);
                if (const bool *b = std::get_if<bool>(&old); !b || *b != value)
                    native_array_write(array, k, Value{value});
            };
            set(fresh_at->second, is);
            set(pressed_at->second, is && !was);
            set(state_at->second, is);
        }
        for (std::size_t k = 0; k < 4; ++k) {
            const auto key = static_cast<std::size_t>(keys[k]);
            if (held[key])
                *v[v_tup + k] = std::int32_t{1};
            if (released[key])
                *v[v_tup + k] = std::int32_t{0};
            if (on[k])
                *v[v_up + k] = true;
            else
                *v[v_up + k] = std::int32_t{0};
        }
        *v[v_idle] = !busy;
        if (bcmp(bv(v[v_canquit]), 1, 3)) {
            native_add_int(*v[v_spec], 1);
            if (bcmp(bv(v[v_spec]), 6, 5))
                *v[v_debug] = std::int32_t{0};
            *v[v_quit] = std::int32_t{0};
        }
        return true;
    }
    int battle_control_code = -1, battle_check_code = -1;
    // Sans's blasters: the flight in, the turn and the beam.
    [[gnu::noinline]] bool battle_blaster(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("con", "skip", "idealx", "idealy", "idealrot", "btimer", "terminal", "bt", "bb", "fade", "xx", "yy"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"con", "skip", "idealx", "idealy", "idealrot", "pause"};
        std::array<Value *, 6> v;
        if (!bfind(*self, names, v) || !blook(cv) || !bplain({cv.speed, cv.direction}) || bv(v[1]) < 0)
            return false;
        const double con = bv(v[0]);
        const auto draw = [&] {
            bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x), bv(cv.y),
                    bv(cv.image_xscale), bv(cv.image_yscale), bv(cv.image_angle), static_cast<unsigned>(bv(cv.image_blend)),
                    bv(cv.image_alpha));
        };
        const auto near = [&](Value &value, double ideal) {
            double at = value_number(value);
            at += std::floor((ideal - at) / 3);
            if (bcmp(at, ideal, 1))
                at += 1;
            if (bcmp(at, ideal, 6))
                at -= 1;
            if (bcmp(std::fabs(at - ideal), 3, 1))
                at = ideal;
            value = at;
            return at;
        };
        if (con == 1 || con == 3) {
            const bool turns = con == 3 || bcmp(bv(v[1]), 1, 3);
            if (!turns && !bcmp(bv(v[1]), 0, 3))
                return false;
            draw();
            bool there = true;
            if (con == 1) {
                const double x = near(*cv.x, bv(v[2])), y = near(*cv.y, bv(v[3]));
                there = bcmp(std::fabs(x - bv(v[2])), 0.1, 1) && bcmp(std::fabs(y - bv(v[3])), 0.1, 1);
            }
            if (turns)
                there = bcmp(std::fabs(bv(v[4]) - near(*cv.image_angle, bv(v[4]))), 0.01, 1) && there;
            native_geometry_write(*self);
            if (there) {
                *v[0] = std::int32_t{turns ? 4 : 2};
                *cv.alarm[4] = turns ? *v[5] : Value{std::int32_t{2}};
            }
            return true;
        }
        if (con == 0 || con == 2 || con == 4) {
            draw();
            return true;
        }
        if (con == 5 || con == 6) {
            draw();
            if (con == 5) {
                *v[0] = std::int32_t{6};
                *cv.alarm[4] = std::int32_t{4};
            }
            native_add_int(*cv.image_index, 1);
            return true;
        }
        static constexpr std::array<const char *, 6> beam{"btimer", "terminal", "bt", "fade", "bbsiner", "col_o"};
        std::array<Value *, 6> b;
        Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (con != 7 || !bfind(*self, beam, b) || !bplain({room_w, room_h}) || !bcmp(bv(b[0]), 0, 6) || bhearts(self).many)
            return false;
        draw();
        if (bcmp(bv(cv.image_index), 4, 3))
            *cv.image_index = std::int32_t{5};
        else if (bcmp(bv(cv.image_index), 5, 3))
            *cv.image_index = std::int32_t{4};
        *cv.direction = bv(v[4]) + 90;
        native_add_int(*b[0], 1);
        const double scale = bv(cv.image_xscale), x = bv(cv.x), y = bv(cv.y);
        double speed = bv(cv.speed), bt = bv(b[2]);
        if (bcmp(bv(b[0]), 5, 1)) {
            speed += 1;
            bt += std::floor(35 * scale / 4);
        } else {
            speed += 4;
        }
        const double wide = bsprite_width(cv), tall = bsprite_height(cv);
        if (bcmp(x, -wide, 1) || bcmp(x, bv(room_w) + wide, 6) || bcmp(y, bv(room_h) + tall, 6) || bcmp(x, -tall, 1))
            speed = 0;
        motion_written(*self);
        *cv.speed = speed;
        bturn(cv);
        bool over = false;
        if (bcmp(bv(b[0]), 5 + bv(b[1]), 6)) {
            bt *= 0.8;
            *b[3] = bv(b[3]) - 0.1;
            balpha(bv(b[3]));
            over = bcmp(bt, 2, 2);
        }
        *b[2] = bt;
        if (over)
            bdestroy(self);
        native_add_int(*b[4], 1);
        const double bb = std::sin(bv(b[4]) / 1.5) * bt / 4, angle = bv(cv.image_angle), half = scale / 2;
        const double rad = (angle - 90) * 3.141592653589793 / 180, c = std::cos(rad), sn = -std::sin(rad);
        const double xx = 70 * c * half, yy = 70 * sn * half;
        const auto spread = [&] {
            const double first = canonical_double(random) * 2;
            return first - canonical_double(random) * 2;
        };
        const double rr = spread(), rr2 = spread(), xxx = 1000 * c, yyy = 1000 * sn;
        bcolor(16777215);
        Canvas &target = builtin_prologue();
        const double fx = x + xx + rr, fy = y + yy + rr2;
        assets.draw_line(target, fx, fy, x + xxx + rr, y + yyy + rr2, bt + bb);
        const double xxa = 50 * c * half, yya = 50 * sn * half, xxb = 60 * c * half, yyb = 60 * sn * half;
        assets.draw_line(target, fx, fy, x + xxa + rr, y + yya + rr2, bt / 2 + bb);
        assets.draw_line(target, fx, fy, x + xxb + rr, y + yyb + rr2, bt / 1.25 + bb);
        const double turn = angle * 3.141592653589793 / 180, nx = std::cos(turn), ny = -std::sin(turn);
        const std::pair<const char *, double> kept[] = {{"bb", bb},   {"xx", xx},   {"yy", yy},   {"rr", rr},   {"rr2", rr2},
                                                        {"xxx", xxx}, {"yyy", yyy}, {"xxa", xxa}, {"yya", yya}, {"xxb", xxb},
                                                        {"yyb", yyb}, {"nx_factor", nx}, {"ny_factor", ny}};
        for (const auto &[name, value] : kept)
            vars[name] = value;
        if (bcmp(bv(b[5]), 1, 3) && bcmp(bv(b[3]), 0.8, 5)) {
            BHearts hearts = bhearts(self);
            for (int k = 0; k < 8; ++k) {
                const double side = (k < 4 ? -1 : 1) * ((k & 3) / 4.0), at_x = bv(cv.x), at_y = bv(cv.y), w = bv(b[2]);
                const double dx = nx * w / 2 * side, dy = ny * w / 2 * side;
                if (bline_hits(hearts, at_x + xx + dx, at_y + yy + dy, at_x + xxx + dx, at_y + yyy + dy)) {
                    vars["cl"] = std::int32_t{k & 3};
                    bevent(self, 7);
                    hearts = bhearts(self);
                }
            }
            vars["cl"] = std::int32_t{4};
        }
        if (bcmp(bv(b[5]), 0, 3))
            *b[5] = std::int32_t{1};
        balpha(1);
        return true;
    }
    // Asgore: eight parts, six of them breathing.
    [[gnu::noinline]] bool battle_asgore(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("part", "partx", "party", "siner", "fakeanim", "moving", "i"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 4> names{"siner", "fakeanim", "moving", "i"};
        Value **const s = var_slots(*self, names);
        ArrayPtr *const part = barray(*self, "part", 8), *const px = barray(*self, "partx", 8), *const py = barray(*self, "party", 8);
        if (!part || !px || !py || !bplain({s[0], s[1], s[2], cv.x, cv.y}) || !(bv(s[1]) >= 0))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), look = bv(s[1]);
        Canvas &target = builtin_prologue();
        for (int i = 0; i < 8; ++i)
            bsprite(target, static_cast<int>(value_number(*(*part)->elements.find(i))), look, x + value_number(*(*px)->elements.find(i)),
                    y + value_number(*(*py)->elements.find(i)), 2, 2);
        if (!s[3])
            s[3] = &self->vars["i"];
        *s[3] = std::int32_t{8};
        native_add_int(*s[0], 1);
        *s[1] = look + 0.1;
        if (bcmp(bv(s[2]), 1, 3)) {
            bown(py);
            double wave = 0, late = 0;
            flame_sincos(bv(s[0]) / 15, wave, late);
            const auto move = [&](int k, double by) {
                Value &at = *(*py)->elements.find(k);
                at = value_number(at) + by;
            };
            move(7, wave * 0.3);
            move(6, wave * 0.2);
            move(5, late * 0.1);
            move(4, late * 0.1);
            move(3, wave * 0.1);
            move(0, wave * 0.05);
        }
        static constexpr std::array<std::int32_t, 8> pictures{632, 640, 639, 638, 635, 634, 637, 636};
        bool same = true;
        for (int k = 0; k < 8; ++k)
            same = same && value_number(*(*part)->elements.find(k)) == pictures[static_cast<std::size_t>(k)];
        if (!same) {
            bown(part);
            for (int k = 0; k < 8; ++k)
                *(*part)->elements.find(k) = pictures[static_cast<std::size_t>(k)];
        }
        return true;
    }
    // His spear, with the arms that hold it.
    [[gnu::noinline]] bool battle_asgorespear(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("debuggo", "siner", "angle", "armtest", "color", "point1x", "point1y", "armlength", "armangle", "armsize"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"debuggo", "siner", "angle", "armtest", "color"};
        std::array<Value *, 5> v;
        if (!bfind(*self, names, v) || !blook(cv) || bcmp(bv(v[0]), 1, 3) || bv(v[4]) < 0)
            return false;
        const InstancePtr body = bcmp(bv(v[3]), 1, 3) ? bfirst(489, self) : InstancePtr{};
        ArrayPtr *px = nullptr, *py = nullptr;
        double body_x = 0, body_y = 0;
        if (body) {
            px = barray(*body, "partx", 6);
            py = barray(*body, "party", 6);
            const auto &bc = body->ensure_cached_vars();
            if (!px || !py || !bplain({bc.x, bc.y}))
                return false;
            body_x = bv(bc.x);
            body_y = bv(bc.y);
        }
        native_add_int(*v[1], 1);
        const double wave = flame_sin(bv(v[1]) / 15), x = bv(cv.x), y = bv(cv.y) + wave * 0.3, angle = bv(v[2]) + wave * 0.02;
        *cv.y = y;
        native_geometry_write(*self);
        *v[2] = angle;
        const double rad = angle * 3.141592653589793 / 180, c = flame_sin(rad, true), sn = -flame_sin(rad), xhand = 55 * c, yhand = 55 * sn;
        double rx = x + xhand * 2, ry = y + yhand * 2;
        vars["xhand1"] = xhand;
        vars["yhand1"] = yhand;
        Canvas &target = builtin_prologue();
        if (body) {
            double px1 = value_number(*(*px)->elements.find(5)) + 14 + body_x, py1 = value_number(*(*py)->elements.find(5)) + 64 + body_y;
            const double tx = x - xhand, ty = y - yhand;
            double length = std::hypot(tx - px1, ty - py1), size = length / 40;
            if (bcmp(size, 0.35, 1))
                size = 0;
            bsprite(target, 633, 0, px1, py1, size * 2, 2, gml_direction(py1 - ty, tx - px1));
            px1 = value_number(*(*px)->elements.find(4)) + 34 + body_x;
            py1 = value_number(*(*py)->elements.find(4)) + 64 + body_y;
            length = std::hypot(rx - px1, ry - py1);
            if (bcmp(length, 100, 6)) {
                const double off = (length - 100) / 2;
                vars["armoff"] = off;
                rx = x + (55 - off) * c * 2;
                ry = y + (55 - off) * sn * 2;
                length = std::hypot(rx - px1, ry - py1);
            }
            const double turned = gml_direction(py1 - ry, rx - px1);
            if (bcmp(turned, 100, 6))
                py1 -= 12;
            size = length / 40;
            if (bcmp(size, 0.6, 1))
                size = 0;
            bsprite(target, 633, 0, px1, py1, size * 2, 2, turned);
            vars["point1x"] = px1;
            vars["point1y"] = py1;
            vars["armlength"] = length;
            vars["armangle"] = turned;
            vars["armsize"] = size;
        }
        vars["rdistx"] = rx;
        vars["rdisty"] = ry;
        const double look = bv(cv.image_index);
        bsprite(target, static_cast<int>(bv(cv.sprite_index)), look, x, y, 2, 2, angle, static_cast<unsigned>(bv(v[4])));
        bsprite(target, 642, look, rx, ry, 2, 2, angle);
        bsprite(target, 643, look, x - xhand, y - yhand, 2, 2, angle);
        return true;
    }
    [[gnu::noinline]] bool battle_migospel(const InstancePtr &self) {
        static constexpr std::array<const char *, 8> names{"pause", "sad", "siner", "timer", "timer_e", "bodyy", "eyey", "mouth_index"};
        if (REGML_ENGINE_HAS_ANY("pause", "sad", "siner", "timer", "timer_e", "bodyy", "eyey", "mouth_index", "simer"))
            return false;
        auto &cv = self->ensure_cached_vars();
        Value **const s = bvars(*self, names);
        if (!s || !blook(cv) || !(bv(s[7]) >= 0))
            return false;
        const bool paused = bcmp(bv(s[0]), 1, 3), calm = bcmp(bv(s[1]), 0, 3), sad = bcmp(bv(s[1]), 1, 3);
        if ((!paused && !bcmp(bv(s[0]), 0, 3)) || (!calm && !sad))
            return false;
        if (paused) {
            for (const std::size_t k : {2, 6, 4, 5, 7})
                *s[k] = std::int32_t{0};
        } else if (calm) {
            native_add_int(*s[2], 1);
            native_add_int(*s[3], 1);
            native_add_int(*s[4], 1);
            *s[5] = std::floor(std::sin(bv(s[2]) / 6) * 2);
        } else {
            for (const std::size_t k : {3, 4, 5})
                *s[k] = std::int32_t{0};
            *s[6] = std::int32_t{-20};
            *s[2] = bv(s[2]) + 0.2;
            *s[7] = bv(s[7]) + 0.25;
        }
        const double x = bv(cv.x), y = bv(cv.y), alpha = bv(cv.image_alpha), wave = std::sin(bv(s[2]) / 4) * 2, body = bv(s[5]),
                     eye = bv(s[6]), eye_frame = eye < 0 ? bv(cv.image_index) : eye, mouth = bv(s[7]);
        Canvas &target = builtin_prologue();
        const auto draw = [&](int sprite, double frame_at, double at_x, double at_y, double xs) {
            bsprite(target, sprite, frame_at, at_x, at_y, xs, 2, 0, 0xffffff, alpha);
        };
        draw(843, 0, x + wave, y + 58 + wave, 2);
        draw(843, 0, x + 52 - wave, y + 58 + wave, -2);
        draw(844, 0, x + wave, y + 72 - wave, 2);
        draw(844, 0, x + 52 - wave, y + 72 - wave, -2);
        draw(839, 0, x, y + 100, 2);
        draw(839, 0, x + 50, y + 100, -2);
        draw(836, 0, x, y + body, 2);
        const double face_y = std::floor(y + 50 + body + eye);
        if (!paused) {
            draw(837, calm ? eye_frame : mouth, x + 6, face_y, 2);
            draw(calm ? 840 : 842, calm ? std::floor(mouth) : 0, x + 8, y + 66 + body, 2);
        } else {
            draw(838, eye_frame, x + 6, face_y, 2);
            draw(841, 0, x + 8, y + 66 + body, 2);
        }
        if (bcmp(bv(s[3]), 40, 5) && bcmp(bv(s[3]), 50, 2))
            *s[7] = bv(s[7]) + 0.5;
        if (bcmp(bv(s[3]), 51, 3)) {
            *s[3] = std::int32_t{0};
            *s[7] = std::int32_t{0};
        }
        if (calm) {
            const double at = bv(s[4]);
            if (bcmp(at, 90, 6) && bcmp(at, 110, 2))
                *s[6] = bv(s[6]) - 0.8;
            if (bcmp(at, 150, 6) && bcmp(at, 170, 2))
                *s[6] = bv(s[6]) + 0.8;
            if (bcmp(at, 180, 3))
                *s[4] = std::int32_t{0};
        }
        if (paused)
            self->vars["simer"] = std::int32_t{0};
        return true;
    }
    [[gnu::noinline]] bool battle_whimsalot(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "pause", "goof"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"siner", "pause", "goof"};
        Value **const s = var_slots(*self, names);
        if (!bplain({s[0], s[1], cv.x, cv.y}) || !bcmp(bv(s[1]), 0, 3) || !(bv(s[0]) >= 0))
            return false;
        native_add_int(*s[0], 1);
        const double n = bv(s[0]), goof = std::sin(n / 5), x = bv(cv.x), y = bv(cv.y), wing = std::sin(n / 2.5) * 30 - 15;
        if (!s[2])
            s[2] = &self->vars["goof"];
        *s[2] = goof;
        Canvas &target = builtin_prologue();
        bsprite(target, 510, n / 15, x + 60, y + 40 - goof * 2, 2, 2, wing);
        bsprite(target, 510, n / 15, x + 14, y + 40 - goof * 2, -2, 2, -wing);
        bsprite(target, 507, n / 18, x, y + 50 + goof * 6, 2, 2);
        bsprite(target, 508, n / 10, x + 6, y + goof * 8, 2, 2);
        return true;
    }
    [[gnu::noinline]] bool battle_wizard(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "pause", "exist", "offx", "parent", "sam", "sim", "som", "orbspr", "stare1", "stare2"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"siner", "pause", "exist", "offx", "parent", "sam", "sim", "som"};
        Value **const s = var_slots(*self, names);
        if (!bplain({s[0], s[1], s[2], s[3], s[4], cv.x, cv.y}) || !bcmp(bv(s[1]), 0, 3) || !(bv(s[0]) >= 0) || !(bv(s[2]) >= 0))
            return false;
        const double exist = bv(s[2]) + 1;
        bool stare1 = false, stare2 = false;
        if (!bcmp(exist, 10, 1)) {
            const InstancePtr parent = bfirst(number(*s[4]), self);
            static constexpr std::array<const char *, 2> eyes{"stare1", "stare2"};
            std::array<Value *, 2> e;
            if (!parent || !bfind(*parent, eyes, e))
                return false;
            stare1 = !bcmp(bv(e[0]), 0, 3);
            stare2 = !bcmp(bv(e[1]), 0, 3);
        }
        for (std::size_t k = 5; k < 8; ++k)
            if (!s[k])
                s[k] = &self->vars[names[k]];
        const double n = bv(s[0]), sam = std::sin(n / 5), sim = std::cos(n / 5), som = std::sin(n / 2.5), x = bv(s[3]) + bv(cv.x),
                     y = bv(cv.y);
        *s[5] = sam;
        *s[6] = sim;
        *s[7] = som;
        native_add_int(*s[2], 1);
        Canvas &target = builtin_prologue();
        bsprite(target, 463, 0, x - 23 - sam * 5, y + 80 - sam * 6, 2, 2, -40 - sam * 10);
        bsprite(target, 463, 0, x + 19 + sam * 5, y + 80 - sam * 6, -2, 2, 40 + sam * 10);
        bsprite(target, 465, 0, x - 2, y + 52 + sam, 2, 2, -sam * 10);
        bsprite(target, 465, 0, x - 2, y + 52 + sam, -2, 2, sam * 10);
        bsprite(target, 464, 0, x - 34, y + 52 + sam, 2, 1.8 - sam * 0.2);
        bsprite(target, 466, 0, x - 6 + sam, y + 2 + sam * 8, 2, 2);
        bsprite(target, 468, 0, x + 2 + sim, y + 4 + sam * 10, 2, 2);
        const double still = stare1 ? exist : 1, still2 = stare2 ? exist : 1;
        bsprite(target, 459, stare1 ? n / exist : n / 3, x - 44, y + 16 + som * 2 / still, -2, -2);
        bsprite(target, 459, stare2 ? n / exist : n / 3, x + 70, y + 6 + som * 5 / still2, -2, -2);
        native_add_int(*s[0], 1);
        self->vars["orbspr"] = std::int32_t{459};
        return true;
    }
    [[gnu::noinline]] bool battle_finalknight(const InstancePtr &self) {
        static constexpr std::array<const char *, 14> names{"siner", "pause", "asleep", "anim_e", "anim_e2", "anim_l", "anim_l2",
                                                            "anim_l3", "anim_h", "anim_h2", "anim_m", "anim_m2", "offx", "offy"};
        if (REGML_ENGINE_HAS_ANY("siner", "pause", "asleep", "anim_e", "anim_l", "anim_h", "anim_m", "offx", "offy"))
            return false;
        auto &cv = self->ensure_cached_vars();
        std::array<Value *, 14> v;
        if (!bfind(*self, names, v) || !bplain({cv.x, cv.y}) || !bcmp(bv(v[1]), 0, 3) || !(bv(v[0]) >= 0) || !(bv(v[4]) >= 0) ||
            !(bv(v[9]) >= 0) || !(bv(v[11]) >= 0))
            return false;
        const double asleep = bv(v[2]);
        if (!bcmp(bv(v[5]), 285, 1) || !(bcmp(asleep, 0, 3) || bcmp(asleep, 1, 3) || bcmp(asleep, 2, 3)))
            return false; // the head's shake, some of it at random
        native_add_int(*v[0], 1);
        native_add_int(*v[3], 1);
        if (bcmp(bv(v[3]), 30, 6) && bcmp(bv(v[3]), 60, 1))
            native_add_int(*v[4], 1);
        if (bcmp(bv(v[3]), 180, 6)) {
            *v[4] = std::int32_t{0};
            *v[3] = std::int32_t{0};
        }
        native_add_int(*v[5], 1);
        if (bcmp(bv(v[5]), 60, 5) && bcmp(bv(v[5]), 120, 1))
            *v[6] = bv(v[6]) - 0.5;
        if (bcmp(bv(v[5]), 150, 5)) {
            native_add_int(*v[6], 6);
            if (bcmp(bv(v[6]), 0, 5)) {
                // To the shake: its first frame.
                *v[7] = std::int32_t{0};
                *v[6] = std::int32_t{-3};
                *v[5] = std::int32_t{300};
            }
        }
        native_add_int(*v[8], 1);
        if (bcmp(bv(v[8]), 50, 6) && bcmp(bv(v[8]), 75, 1))
            native_add_int(*v[9], 1);
        if (bcmp(bv(v[8]), 100, 6))
            *v[8] = std::int32_t{0};
        native_add_int(*v[10], 1);
        const double blink = bv(v[10]);
        if ((bcmp(blink, 150, 6) && bcmp(blink, 180, 1)) || (bcmp(blink, 240, 6) && bcmp(blink, 270, 1)))
            native_add_int(*v[11], 1);
        if (bcmp(blink, 300, 6)) {
            *v[10] = std::int32_t{0};
            *v[11] = std::int32_t{0};
        }
        const int how = bcmp(asleep, 0, 3) ? 0 : bcmp(asleep, 1, 3) ? 1 : 2;
        const double x = bv(v[12]) + bv(cv.x), y = bv(v[13]) + bv(cv.y), n = bv(v[0]);
        Canvas &target = builtin_prologue();
        bsprite(target, 478 + how, bv(v[4]) / 3, x + 94 + std::sin(n / 10) * 6, y + 70, 2, 2);
        bsprite(target, 488, 0, x, y, 2, 2);
        bsprite(target, 481, how == 2 ? 0 : bv(v[9]) / 4, x + 70, y + 2, 2, 2);
        static constexpr std::array<int, 3> mouths{483, 485, 486};
        bsprite(target, mouths[static_cast<std::size_t>(how)], bv(v[11]) / 6, x + 98, y + 84, 2, 2);
        bsprite(target, 487, n / 5, x + 64, y + 96, 2, 2);
        bsprite(target, 477, 0, x + bv(v[7]), y + bv(v[6]), 2, 2);
        return true;
    }
    [[gnu::noinline]] bool battle_kissy(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "size"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"siner", "size"};
        Value **const s = bvars(*self, names);
        if (!s)
            return false;
        native_add_int(*s[0], 1);
        if (bcmp(bv(s[1]), 1, 1))
            *s[1] = bv(s[1]) + 0.1;
        const double n = bv(s[0]), size = bv(s[1]) + std::sin(n / 2) * 0.1;
        *cv.image_angle = std::sin(n / 4) * 12;
        *cv.image_xscale = size;
        *cv.image_yscale = size;
        native_geometry_write(*self);
        return true;
    }
    // Whether one of the object's instances, or an heir's, is where the box is.
    bool bany_in(int object, const InstancePtr &self, double x1, double y1, double x2, double y2) {
        const double left = std::min(x1, x2), right = std::max(x1, x2), top = std::min(y1, y2), bottom = std::max(y1, y2);
        bool hit = false;
        visit_target_candidates(object, [&](const InstancePtr &instance) {
            if (!instance->alive || instance->deactivated || instance == self)
                return false;
            const auto b = bounds(*instance);
            hit = b.valid && right >= b.left && left < b.right && bottom >= b.top && top < b.bottom;
            return hit;
        });
        return hit;
    }
    // Mettaton's falling robots, until they throw or are shot.
    [[gnu::noinline]] bool battle_mettfodder(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("early", "flash", "type"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"early", "flash"};
        Value **const s = bvars(*self, names);
        std::array<double, 4> box;
        if (!s || !bplain({cv.x, cv.y, cv.hspeed, cv.vspeed, cv.image_index, cv.image_speed, cv.alarm[4]}) || !bborder(box))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), early = bv(s[0]);
        Value *const room_h = engine_ref(battle_refs[3], "room_height");
        if (!bplain({room_h}) || bcmp(bv(s[1]), 3, 6) || bcmp(y, bv(room_h), 6) || bany_in(740, self, x + 2, y + 2, x + 22, y + 22))
            return false;
        double v = bv(cv.vspeed);
        if (bcmp(y, box[2] - early - 15, 6) && bcmp(bv(s[1]), 0, 3)) {
            *s[1] = std::int32_t{1};
            *cv.alarm[4] = std::int32_t{20};
        }
        if (bcmp(bv(s[1]), 1, 3) && bcmp(early, 20, 2) && bcmp(v, 1.5, 6))
            v -= 0.15;
        if (bcmp(early, 20, 6) && bcmp(y, box[2] - 35, 6) && bcmp(v, 1.5, 6))
            v -= 0.15;
        if (v != bv(cv.vspeed)) {
            motion_written(*self);
            *cv.vspeed = v;
            bvelocity(cv);
        }
        if (bcmp(bv(s[1]), 2, 3)) {
            *s[1] = std::int32_t{3};
            *cv.alarm[4] = std::int32_t{30};
        }
        if (bcmp(bv(s[1]), 3, 3) && bcmp(bv(cv.alarm[4]), 26, 1))
            *cv.image_speed = 0.5;
        if (bcmp(bv(cv.image_index), 16, 6) && bcmp(bv(cv.image_speed), 0, 6)) {
            *cv.image_index = std::int32_t{0};
            *cv.image_speed = std::int32_t{0};
        }
        return true;
    }
    // His bombs, until one is shot or touched.
    [[gnu::noinline]] bool battle_plusbomb(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("col", "side", "shot", "s", "sp", "sf"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"side", "shot", "s", "sp", "sf", "col"};
        Value **const s = var_slots(*self, names);
        const auto start = self->vars.find("xstart");
        const auto b = bounds(*self);
        if (!bplain({s[0], s[1], s[2], s[3], s[4], cv.x, cv.y, cv.sprite_index, cv.image_xscale}) || !b.valid ||
            start == self->vars.end() || !native_plain(start->second) || bcmp(bv(s[1]), 0, 6) || bv(s[3]) == 0)
            return false;
        const double x = bv(cv.x), y = bv(cv.y), wide = bsprite_width(cv), side = bv(s[0]);
        const double x1 = std::floor(b.left), y1 = std::floor(b.top), x2 = std::ceil(b.right) - 1, y2 = std::ceil(b.bottom) - 1;
        const auto busy = [&](double by) {
            return bany_in(744, self, x1 + by, y1, x2 + by, y2) || bany_in(740, self, x + 2 + by, y + 6, x + 22 + by, y + 28);
        };
        if (busy(0) || (bcmp(side, 1, 3) && busy(wide + 1)) || (bcmp(side, 2, 3) && busy(-wide - 1)))
            return false;
        if (!s[5])
            s[5] = &self->vars["col"];
        *s[5] = std::int32_t{0};
        native_add_int(*s[2], 1);
        *cv.x = value_number(start->second) + std::sin(bv(s[2]) / bv(s[3])) * bv(s[4]);
        native_geometry_write(*self);
        return true;
    }
    // Mettaton EX on the dance floor.
    [[gnu::noinline]] bool battle_mettex(const InstancePtr &self) {
        static constexpr std::array<const char *, 28> names{
            "noleg", "legr", "legl", "arml", "armr", "sineron", "siner", "rsin", "lsin", "dsf", "myblend", "myalpha", "noarm", "bodyopen",
            "bodyimg", "heartdead", "endface", "hurt", "face_set", "faceno", "pause", "legmode", "fadewhite", "legrh", "leglh", "legh",
            "offangle", "xoffr"};
        enum { v_noleg, v_legr, v_legl, v_arml, v_armr, v_sineron, v_siner, v_rsin, v_lsin, v_dsf, v_blend, v_alpha, v_noarm, v_bodyopen,
               v_bodyimg, v_heartdead, v_endface, v_hurt, v_faceset, v_faceno, v_pause, v_legmode, v_fadewhite, v_legrh, v_leglh, v_legh,
               v_offangle, v_xoffr };
        if (REGML_ENGINE_HAS_ANY("noleg", "legr", "legl", "arml", "armr", "sineron", "siner", "rsin", "lsin", "dsf", "myblend", "myalpha"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        std::array<Value *, 28> v;
        if (!bfind(*self, names, v) || !bplain({cv.x, cv.y}))
            return false;
        const auto one = [&](int k) { return bcmp(bv(v[static_cast<std::size_t>(k)]), 1, 3); };
        const auto none = [&](int k) { return bcmp(bv(v[static_cast<std::size_t>(k)]), 0, 3); };
        const auto face = native_global_number("faceemotion");
        const double arm_l = bv(v[v_arml]), arm_r = bv(v[v_armr]);
        std::array<double, 4> box;
        const bool dances = one(v_sineron);
        const InstancePtr floor_at = dances ? bfirst(760, self) : InstancePtr{};
        if (!none(v_noleg) || !none(v_noarm) || !none(v_hurt) || !none(v_pause) || one(v_fadewhite) || !face || !(*face >= 0) ||
            bv(v[v_blend]) < 0 || bv(v[v_faceno]) < 0 || bv(v[v_bodyimg]) < 0 || arm_l < 0 || arm_l > 7 || arm_r < 0 || arm_r > 7 ||
            arm_l != std::floor(arm_l) || arm_r != std::floor(arm_r))
            return false;
        if (dances && (!floor_at || !native_plain(*floor_at->ensure_cached_vars().y) || !bborder(box) ||
                       (bcmp(box[2], 250, 1) ? none(v_legmode) : one(v_legmode))))
            return false;
        struct Leg {
            int kind, sprite, x, y, h;
        };
        static constexpr Leg right[] = {{0, 520, -14, 10, 36}, {1, 521, -16, 6, 8}, {2, 528, -10, 14, 60}, {3, 526, -10, 14, 30},
                                        {4, 527, -18, 2, 42}, {9, 524, 20, 6, 8},  {10, 525, 15, 2, 0}};
        static constexpr Leg left[] = {{0, 520, -14, 10, 36}, {1, 521, -16, 6, 8}, {2, 528, -10, 14, 60}, {3, 526, -10, 14, 30},
                                       {4, 527, -18, 2, 42}, {9, 522, -5, 2, 6},  {10, 523, 0, 5, 2}};
        const auto leg = [](const auto &table, double kind) -> const Leg * {
            for (const auto &at : table)
                if (at.kind == kind)
                    return &at;
            return nullptr;
        };
        const Leg *const r = leg(right, bv(v[v_legr])), *const l = leg(left, bv(v[v_legl]));
        if (!r || !l)
            return false;
        const auto set = [&](const char *name, std::int32_t value) { // these seldom change
            Value &at = vars[name];
            if (const auto *old = std::get_if<std::int32_t>(&at); !old || *old != value)
                at = value;
        };
        set("legrsprite", r->sprite);
        *v[v_xoffr] = std::int32_t{r->x};
        set("yoffr", r->y);
        *v[v_legrh] = std::int32_t{r->h};
        set("leglsprite", l->sprite);
        set("xoffl", l->x);
        set("yoffl", l->y);
        *v[v_leglh] = std::int32_t{l->h};
        const int arm_l_sprite = 529 + static_cast<int>(arm_l), arm_r_sprite = 529 + static_cast<int>(arm_r);
        set("armlsprite", arm_l_sprite);
        set("armrsprite", arm_r_sprite);
        const std::int32_t height = 2 * std::max(l->h, r->h);
        *v[v_legh] = height;
        if (r->kind < 9 && l->kind < 9) {
            *v[v_offangle] = std::int32_t{0};
            if (l->h > 10 || (r->h > 10 && dances))
                native_add_int(*v[v_siner], 1);
            if (dances) {
                native_add_int(*v[v_rsin], 1);
                native_add_int(*v[v_lsin], 1);
            }
            *v[l->h > r->h ? v_lsin : v_rsin] = std::int32_t{0};
            if (std::abs(l->h - r->h) < 5) {
                *v[v_lsin] = std::int32_t{0};
                *v[v_rsin] = std::int32_t{0};
            }
        } else {
            if (l->kind == 10)
                *v[v_lsin] = std::int32_t{0};
            if (dances) {
                native_add_int(*v[v_siner], 1);
                native_add_int(*v[v_rsin], 1);
                native_add_int(*v[v_lsin], 1);
            }
            *v[v_offangle] = std::int32_t{10};
        }
        const double shake = bv(v[v_dsf]), ds1 = canonical_double(random) * (shake * 2) - shake,
                     ds2 = canonical_double(random) * (shake * 2) - shake;
        vars["ds1"] = ds1;
        vars["ds2"] = ds2;
        const double x = bv(cv.x), y = bv(cv.y), n = bv(v[v_siner]), wave = std::sin(n / 3.5), late = std::cos(n / 3.5),
                     dip = std::sin(n / 2) * 0.05, alpha = bv(v[v_alpha]);
        const auto blend = static_cast<unsigned>(bv(v[v_blend]));
        Canvas &target = builtin_prologue();
        const auto draw = [&](int sprite, double frame_at, double at_x, double at_y, double xs = 2, double ys = 2, double angle = 0) {
            bsprite(target, sprite, frame_at, at_x, at_y, xs, ys, angle, blend, alpha);
        };
        draw(r->sprite, 0, x + 90 + r->x, y + 120 + r->y - height - dip, 2, 2 - wave * 0.05,
             std::sin(bv(v[v_rsin]) / 7) * 10 - bv(v[v_offangle]));
        draw(l->sprite, 0, x + 90 - l->x - 32, y + 120 + l->y - height - dip, -2, 2 - wave * 0.05, std::sin(bv(v[v_lsin]) / 7) * 10);
        const double arm_y = y - height + 80 + late * 2;
        if (arm_l != 5)
            draw(arm_l_sprite, 0, x + 36 + wave, arm_y);
        if (arm_r != 5)
            draw(arm_r_sprite, 0, x + 110 + wave, arm_y, -2);
        if (one(v_bodyopen)) {
            if (bcmp(bv(v[v_bodyimg]), 5, 1))
                *v[v_bodyimg] = bv(v[v_bodyimg]) + 0.25;
        } else if (bcmp(bv(v[v_bodyimg]), 0, 6)) {
            *v[v_bodyimg] = bv(v[v_bodyimg]) - 0.25;
        }
        const double body_x = x + 72 + wave + ds1, body_y = y - height + 134 + late * 2 + ds2;
        draw(579, bv(v[v_bodyimg]), body_x, body_y);
        if (none(v_heartdead) && !bfirst(421, self) && !bfirst(450, self))
            draw(580, 0, body_x + 66, body_y + 108);
        const double face_y = y + 40 - height + late * 3;
        if (none(v_endface)) {
            if (none(v_faceset))
                draw(516, bv(v[v_faceno]), x + 68, face_y);
            if (one(v_faceset))
                draw(519, *face, x + 68 - ds1, face_y - ds2);
        } else {
            draw(517, *face, x + 68, face_y);
        }
        if (arm_l == 5)
            draw(arm_l_sprite, 0, x + 42 + wave, arm_y);
        if (arm_r == 5)
            draw(arm_r_sprite, 0, x + 110 + wave, arm_y, -2);
        *v[v_hurt] = std::int32_t{0};
        if (dances) {
            *cv.y = bv(floor_at->ensure_cached_vars().y) - 136;
            native_geometry_write(*self);
        }
        return true;
    }
    // Undyne's shield of the green heart. A spear on it goes to the bytecode's own calls.
    [[gnu::noinline]] bool battle_spearblocker(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("flash", "x_blue", "dir", "idealdir", "neg", "old", "dif", "t", "r", "tideal", "col", "col2"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"flash", "x_blue", "dir", "idealdir", "neg", "old"};
        std::array<Value *, 6> v;
        const InstancePtr keys = bfirst(1575, self);
        static constexpr std::array<const char *, 4> sides{"down", "up", "left", "right"};
        std::array<Value *, 4> k;
        if (!bfind(*self, names, v) || !keys || !bfind(*keys, sides, k) || !bplain({cv.x, cv.y}) || bv(v[1]) < 0)
            return false;
        double ideal = bv(v[3]);
        static constexpr std::array<int, 4> turns{90, 270, 0, 180};
        for (std::size_t i = 0; i < 4; ++i)
            if (value_truthy(*k[i]))
                ideal = turns[i];
        double dir = bv(v[2]);
        if (bcmp(dir, ideal, 4)) // it is turning
            return false;
        const double x = bv(cv.x), y = bv(cv.y), r = 30, t = dir * 3.141592653589793 / 180, c = std::cos(t) * r, sn = std::sin(t) * r;
        const auto blue = static_cast<unsigned>(bv(v[1]));
        bcolor(bcmp(bv(v[0]), 2, 1) ? blue : 255U);
        native_add_int(*v[0], -1);
        const double x1 = x - c - sn, y1 = y + sn - c, x2 = x - c + sn, y2 = y + sn + c;
        assets.draw_line(builtin_prologue(), x1, y1, x2, y2, 3);
        bcolor(blue);
        const double late = t - 0.2, lc = std::cos(late) * r, ls = std::sin(late) * r;
        assets.draw_line(builtin_prologue(), x1, y1, x - lc / 2 + ls / 2, y + ls / 2 + lc / 2, 3);
        bcolor(32768);
        assets.draw_circle(builtin_prologue(), x, y, r, true);
        *v[3] = ideal;
        vars["t"] = t;
        vars["r"] = std::int32_t{30};
        vars["tideal"] = t;
        const std::array<double, 4> bar{x1, y1, x2, y2}, middle{x - 5, y - 5, x + 5, y + 5};
        const auto touch = [&](const std::array<double, 4> &at, bool line, const char *name, int which) {
            Value found{std::int32_t{-4}};
            if (bany_in(266, self, at[0], at[1], at[2], at[3])) {
                const std::array<Value, 7> args{Value{at[0]}, Value{at[1]}, Value{at[2]}, Value{at[3]}, Value{std::int32_t{266}},
                                                Value{std::int32_t{0}}, Value{std::int32_t{1}}};
                found = call_with_target(battle_touch_targets[line ? 0 : 1], line ? "collision_line" : "collision_rectangle", args, self,
                                         InstancePtr{});
            }
            const bool hit = !native_plain(found) || value_number(found) != -4;
            self->vars[name] = std::move(found);
            if (hit)
                bevent(self, which);
        };
        touch(bar, true, "col", 4);
        touch(middle, false, "col2", 5);
        return true;
    }
    CallTarget battle_touch_targets[2]{};
    [[gnu::noinline]] bool battle_undynex(const InstancePtr &self) {
        static constexpr std::array<const char *, 8> names{"movetype", "siner", "pause", "heady", "arm_v", "facetype", "eyetimer", "shakify"};
        if (REGML_ENGINE_HAS_ANY("movetype", "siner", "pause", "heady", "arm_v", "facetype", "eyetimer", "shakify", "s_f", "s_f2", "s_f3"))
            return false;
        auto &cv = self->ensure_cached_vars();
        Value **const s = bvars(*self, names);
        const auto face = native_global_number("faceemotion");
        if (!s || !bplain({cv.x, cv.y}) || bcmp(bv(s[0]), 2, 3) || !bcmp(bv(s[2]), 0, 3) || bcmp(bv(s[7]), 0, 6) || !face ||
            !(*face >= 0) || !(bv(s[1]) >= 0))
            return false;
        const double n = bv(s[1]) + 1.4, x = bv(cv.x), y = bv(cv.y), f = std::sin(n / 6), f2 = std::sin(n / 3), f3 = std::sin(n / 14),
                     head = bv(s[3]), kind = bv(s[5]);
        *s[1] = n;
        double eye = bcmp(kind, 0, 4) ? 1 : bv(s[6]) + 1;
        Canvas &target = builtin_prologue();
        bsprite(target, 327, 0, x + 85, y + f * 3 + head + 4, 2, 2, 70 - f * 15);
        bsprite(target, 330, 0, x + 100, y + 164, 2, 2);
        if (bcmp(bv(s[4]), 0, 3))
            bsprite(target, 331, 0, x + 64 + f * 5, y + 78 + f * 5, 2, 2);
        bsprite(target, 332, 0, x + 136 + f2 * 3, y + 78 + f * 6 + f2 * 2, 2, 2);
        bsprite(target, 328, 0, x + 100, y + 78 + f * 4, 2, 2, -(f * 4));
        bsprite(target, 329, 0, x + 100, y + 122 + f * 2, 2, 2, f * 2);
        const double face_y = y + 28 + f * 2 + head, look = std::floor(n / 3);
        if (bcmp(kind, 0, 3))
            bsprite(target, 322, look, x + 100, face_y, 2, 2);
        if (bcmp(kind, 1, 3))
            bsprite(target, 325, look, x + 100, face_y, 2, 2);
        if (bcmp(kind, 2, 3))
            bsprite(target, 323, *face, x + 100, face_y, 2, 2);
        if (bcmp(eye, 10, 5)) {
            const double e = eye - 10;
            bsprite(target, 321, 0, x + 110, y + 24 + f * 2, e / 4, 2.5 - e / 20, -(f3 * 32), 0xffffff, 1.5 - e / 20);
            if (bcmp(eye, 40, 5))
                eye = 0;
        }
        *s[6] = eye;
        auto &vars = self->vars;
        vars["s_f"] = f;
        vars["s_f2"] = f2;
        vars["s_f3"] = f3;
        return true;
    }
    // The last boss's body, while neither of its two great attacks is on.
    [[gnu::noinline]] bool battle_afinal(const InstancePtr &self) {
        static constexpr std::array<const char *, 11> names{"anim", "siner", "side", "ar_shake", "bodyfader", "cry", "armrot", "ucon", "bcon",
                                                            "darker", "darker_x"};
        if (REGML_ENGINE_HAS_ANY("anim", "siner", "side", "ar_shake", "bodyfader", "cry", "armrot", "ucon", "bcon", "darker", "rx", "ry"))
            return false;
        auto &vars = self->vars;
        auto &cv = self->ensure_cached_vars();
        std::array<Value *, 11> v;
        const auto face = native_global_number("faceemotion");
        if (native_ossafe_code < 0 || !bfind(*self, names, v) || !blook(cv) || !face || !(*face >= 0) || !(bv(v[0]) >= 0) || !(bv(v[1]) >= 0))
            return false;
        const double ucon = bv(v[7]), bcon = bv(v[8]);
        if (!(ucon == 0 || ucon == 3 || ucon == 5) || !(bcmp(bcon, 0, 2) || bcon == 7) || !bcmp(bv(v[9]), 0, 3))
            return false;
        native_add_int(*v[0], 1);
        native_add_int(*v[1], 1);
        native_add_int(*v[2], 2);
        if (bcmp(bv(v[2]), 800, 6))
            native_add_int(*v[2], -800);
        const double n = bv(v[1]), yoff = std::sin(n / 4), yoff2 = std::sin(n / 16), side = bv(v[2]), x = bv(cv.x), y = bv(cv.y),
                     alpha = bv(cv.image_alpha), look = std::floor(bv(v[0]) / 6), fader = bv(v[4]), arm = bv(v[6]);
        const std::int32_t color = bhsv(n * 6, 200, 200);
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        vars["yoff"] = yoff;
        vars["yoff2"] = yoff2;
        vars["thiscolor"] = color;
        bcolor(0);
        native_ossafe_fill(builtin_prologue(), -10, 240, 999, -10);
        bcolor(static_cast<unsigned>(color));
        Canvas &target = builtin_prologue();
        // On the lower screen from the front back, so what the last covers costs nothing.
#if REGML_BLOCKSDS
        const bool below = dsi_battle_routing && dsi_battle_on();
        if (below)
            dsi_battle_behind(true);
        const bool mirrored = below && dsi_battle_mirror(320);
#else
        constexpr bool below = false, mirrored = false;
#endif
        for (int n6 = 0; n6 < (mirrored ? 3 : 6); ++n6) { // the left half is the first below
            const int at = below ? 5 - n6 : n6, half = at / 3, k = at % 3;
            assets.draw_sprite_part(target, 2470, 0, side + k * 60, 0, 276, 216, half ? 0 : 640, 0, half ? 1 : -1, 1,
                                    static_cast<unsigned>(color), 0.5);
        }
#if REGML_BLOCKSDS
        if (below)
            dsi_battle_behind(false);
#endif
        const auto draw = [&](int sprite, double frame_at, double at_x, double at_y, double xs, double angle, double seen) {
            bsprite(target, sprite, frame_at, at_x, at_y, xs, 2, angle, blend, seen);
        };
        draw(2449, look, x + 42, y - 52 + yoff2 * 4, 2, 0, alpha);
        draw(2449, look, x - 44, y - 52 + yoff2 * 4, -2, 0, alpha);
        draw(2444, look, x - 110, y - 52, 2, 0, alpha);
        draw(2444, look, x + 108, y - 52, -2, 0, alpha);
        draw(2448, look, x - 2, y + 146, 2, 0, alpha);
        draw(2446, look, x - 2, y + 68, 2, 0, alpha);
        const double shake = bv(v[3]);
        const auto spread = [&] {
            const double first = canonical_double(random) * shake;
            return first - canonical_double(random) * shake;
        };
        const double rx = spread() * 0.7, ry = spread() * 1.5;
        vars["rx"] = rx;
        vars["ry"] = ry;
        balpha(fader);
        bcolor(0);
        native_ossafe_fill(builtin_prologue(), -10, -10, 999, 999);
        balpha(1);
        const double cry = bv(v[5]);
        if (bcmp(cry, 0, 3))
            draw(2450, *face, x, y, 2, 0, alpha);
        if (bcmp(cry, 1, 3))
            draw(2451, std::floor(n / 8), x + rx / 3, y + ry / 3, 2, 0, alpha);
        if (bcmp(cry, 2, 3))
            draw(2452, std::floor(n / 2), x + rx / 3, y + ry / 3, 2, 0, alpha);
        draw(2454, look, x - 58 + rx, y + 56 + yoff * 2 + ry, 2, arm, alpha - fader);
        draw(2454, look, x + 56 + rx, y + 56 + yoff * 2 + ry, -2, -arm, alpha - fader);
        draw(2455, look, x - 84, y + 32, 2, 0, alpha - fader);
        draw(2455, look, x + 82, y + 32, -2, 0, alpha - fader);
        return true;
    }
    // SCR_NEWLINE: a writer's next line.
    [[gnu::noinline]] bool battle_newline(const InstancePtr &self, std::span<const Value>) {
        if (REGML_ENGINE_HAS_ANY("vtext", "vspacing", "writingx", "writingy", "myx", "myy"))
            return false;
        static constexpr std::array<const char *, 6> names{"vtext", "vspacing", "writingx", "writingy", "myx", "myy"};
        Value **const s = bvars(*self, names);
        if (!s)
            return false;
        if (value_truthy(*s[0])) {
            *s[4] = bv(s[4]) - bv(s[1]);
            *s[5] = *s[3];
        } else {
            *s[4] = *s[2];
            *s[5] = badd(*s[5], *s[1]);
        }
        return true;
    }
    int battle_newline_code = -1;
    // The writer's Begin Step: turns the circling text; goes when it is told to.
    [[gnu::noinline]] bool battle_writer_step(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("shake", "halt", "dfy"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"shake", "halt", "dfy"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.direction, cv.speed}))
            return false;
        if (bcmp(bv(s[0]), 38, 6)) {
            motion_written(*self);
            *cv.speed = std::int32_t{2};
            native_add_int(*cv.direction, 20);
            bturn(cv);
        }
        if (bcmp(bv(s[1]), 3, 3) || bcmp(bv(s[2]), 1, 3))
            bdestroy(self);
        return true;
    }
    // The writer's Alarm 0: the next letter and its sound, for the voices that are one sound.
    [[gnu::noinline]] bool battle_writer_alarm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("stringpos", "originalstring", "txtsound", "textspeed", "sound_enable"))
            return false;
        static constexpr std::array<const char *, 4> names{"stringpos", "txtsound", "textspeed", "sound_enable"};
        Value **const s = bvars(*self, names);
        const auto original = self->vars.find("originalstring");
        const auto typer = native_global_number("typer");
        if (!s || !typer || original == self->vars.end() || !value_is_string(original->second))
            return false;
        const Value holder = original->second;
        const std::string_view text = value_string_view(holder);
        const double from = bv(s[0]), sound = bv(s[1]);
        if (bcmp(*typer, 111, 3) || bcmp(sound, 56, 3) || bcmp(sound, 65, 3) || bcmp(sound, 71, 3) || !(from >= 0) ||
            from != std::floor(from) || from > 1e6)
            return false;
        for (const char c : text)
            if (static_cast<unsigned char>(c) >= 0x80) // more than a byte a letter, perhaps
                return false;
        const int size = static_cast<int>(text.size());
        int at = static_cast<int>(from), advance = 1;
        if (at >= size)
            return true;
        const auto letter = [&](int k) { return k >= 1 && k <= size ? text[static_cast<std::size_t>(k - 1)] : '\0'; };
        const bool loud = value_truthy(*s[3]);
        bool sounds = false;
        double delay = bv(s[2]);
        bool paused = false;
        while (at < size && advance > 0) {
            char ch = letter(++at);
            if (ch == '^') {
                ch = letter(++at);
                if (ch != '0') {
                    if (ch < '1' || ch > '9')
                        return false;
                    delay = (ch - '0') * 10;
                    paused = true;
                    advance = 1;
                }
            } else if (ch == '\\') {
                ch = letter(++at);
                if (ch == 'S') {
                    return false;
                } else if (ch == 'z') {
                    ++at;
                    --advance;
                    sounds = sounds || loud;
                } else if (ch == 'E' || ch == 'F' || ch == 'M' || ch == 'T' || ch == '*') {
                    ++at;
                }
            } else if (ch != '/' && ch != '%' && ch != '&') {
                --advance;
                sounds = sounds || loud;
            }
        }
        *s[0] = std::int32_t{at};
        *self->ensure_cached_vars().alarm[0] = paused ? Value{static_cast<std::int32_t>(delay)} : *s[2];
        if (sounds && letter(at) != ' ') {
            const std::array<Value, 1> which{*s[1]};
            call_with_target(battle_sound_targets[0], "snd_stop", which, self, InstancePtr{});
            call_with_target(battle_sound_targets[1], "snd_play", which, self, InstancePtr{});
        }
        return true;
    }
    CallTarget battle_sound_targets[2]{};
    [[gnu::noinline]] bool battle_roachbullet(const InstancePtr &self) {
        auto &cv = self->ensure_cached_vars();
        const auto turn = native_global_number("turntimer");
        if (!turn || !bplain({cv.hspeed}))
            return false;
        if (bcmp(bv(cv.hspeed), 0, 1) && !bis(cv.image_angle, 180)) {
            *cv.image_angle = std::int32_t{180};
            native_geometry_write(*self);
        }
        if (bcmp(*turn, 1, 1))
            bdestroy(self);
        return true;
    }
    [[gnu::noinline]] bool battle_splinter(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("flush", "iteration", "iend"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"flush", "iteration", "iend"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.image_alpha}))
            return false;
        if (bcmp(bv(s[0]), 1, 3) && bcmp(bv(cv.image_alpha), 1, 1))
            *cv.image_alpha = bv(cv.image_alpha) + 0.1;
        if (bcmp(bv(s[0]), 1, 3) && bcmp(bv(cv.image_alpha), 1, 5)) {
            *s[0] = std::int32_t{2};
            *cv.image_alpha = std::int32_t{1};
        }
        if (bcmp(bv(s[1]), 0, 6) && bcmp(bv(s[0]), 0, 3)) {
            *s[0] = std::int32_t{1};
            *cv.image_alpha = std::int32_t{0};
        }
        if (bcmp(bv(s[2]), bv(s[1]), 3))
            bdestroy(self);
        return true;
    }

    // The spears of Undyne's bridge chases (8 every few frames): fading in over the bridge, and
    // the waits. The moves with the keys, the void, the stab and the end stay in the bytecode.
    [[gnu::noinline]] bool battle_speartile(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("con", "facer", "duty", "active"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 4> names{"con", "facer", "duty", "active"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y, cv.image_alpha}) || bv(s[2]) != 0 || bv(s[3]) != 1)
            return false;
        const double con = bv(s[0]);
        if (con == 1 || con == 3)
            return true;
        if (con != 0)
            return false;
        const double facer = bv(s[1]);
        if (facer != 0) {
            const InstancePtr keys = bfirst(1575, self);
            static constexpr std::array<const char *, 4> sides{"down", "up", "left", "right"};
            std::array<Value *, 4> k;
            if (facer != 1 || !keys || !bfind(*keys, sides, k))
                return false;
            for (const Value *side : k)
                if (!native_plain(*side) || value_number(*side) != 0)
                    return false;
        }
        const double x = bv(cv.x) + 9, y = bv(cv.y) + 35;
        const bool on_void = visit_target_candidates(1043, [&](const InstancePtr &instance) {
            if (!instance->alive || instance->deactivated || instance == self)
                return false;
            const auto b = bounds(*instance);
            return b.valid && x >= b.left && x < b.right && y >= b.top && y < b.bottom && mask_touches(*instance, b, x, y, x, y);
        });
        if (on_void)
            return false;
        *s[1] = std::int32_t{0};
        const double alpha = bv(cv.image_alpha) + 0.070000000000000007;
        *cv.image_alpha = alpha;
        if (bcmp(alpha, 0.90000000000000002, 6)) {
            *cv.image_alpha = std::int32_t{1};
            *s[0] = std::int32_t{1};
            *cv.alarm[4] = std::int32_t{10};
        }
        return true;
    }

    // scr_drawtext_centered_scaled(x, y, text, xscale, yscale): each line ('#' ends one) centred.
    // The credits call it about sixty times a frame, most of them off the screen.
    [[gnu::noinline]] bool battle_centered_text(const InstancePtr &self, std::span<const Value> arguments) {
        if (arguments.size() < 5 || !bplain({&arguments[0], &arguments[1], &arguments[3], &arguments[4]}) ||
            !value_is_string(arguments[2]))
            return false;
        const Value *const surface = engine_ref(text_refs[0], "application_surface"),
                    *const current = engine_ref(text_refs[1], "view_current"),
                    *const view_w = engine_ref(text_refs[2], "view_wview[0]");
        if (!surface || !current || !view_w || !bplain({surface, current, view_w}) || bv(current) != 0 || !(bv(view_w) > 0))
            return false;
        const int raw = static_cast<int>(bv(surface)), id = raw == 0 && app_surface_id != 0 ? app_surface_id : raw;
        const auto drawn = id == 0 ? surfaces.end() : surfaces.find(id);
        if (id != 0 && drawn == surfaces.end())
            return false;
        const double scale = static_cast<double>(id == 0 ? canvas.logical_width() : drawn->second.width()) / bv(view_w);
        const double x = value_number(arguments[0]), xs = value_number(arguments[3]), ys = value_number(arguments[4]);
        const Value held = arguments[2];
        std::string_view text = value_string_view(held);
#if REGML_BLOCKSDS
        // The monsters' roll stays above: its names in the lower screen's box were a small copy.
        struct Quiet {
            bool previous = dsi_subtext_writer_drawing;
            ~Quiet() { dsi_subtext_writer_drawing = previous; }
        } quiet;
        if (self->object >= 0 && static_cast<std::size_t>(self->object) < objects.size() &&
            objects[static_cast<std::size_t>(self->object)].name == "obj_castroll")
            dsi_subtext_writer_drawing = true;
#else
        (void)self;
#endif
        const double line_height = std::nearbyint(assets.text_height(draw_font) * ys);
        double y = std::nearbyint(value_number(arguments[1]) * scale) / scale;
        for (auto end = text.find('#'); end != std::string_view::npos; end = text.find('#')) {
            const auto line = text.substr(0, end + 1);
            text.remove_prefix(end + 1);
            const double width = assets.text_width(draw_font, line) * xs;
            assets.draw_text(builtin_prologue(), draw_font, std::nearbyint((x - width / 2) * scale) / scale, y, line, draw_color,
                             draw_alpha, halign, valign, xs, ys, 0);
            y += line_height;
        }
        const double width = assets.text_width(draw_font, text) * xs;
        assets.draw_text(builtin_prologue(), draw_font, std::nearbyint(x - width / 2), y, text, draw_color, draw_alpha, halign,
                         valign, xs, ys, 0);
        return true;
    }

    static std::int32_t brgb(double r, double g, double b) { // make_color_rgb
        const auto channel = [](double v) { return static_cast<unsigned>(std::clamp(v, 0.0, 255.0)); };
        return static_cast<std::int32_t>((channel(b) << 16) | (channel(g) << 8) | channel(r));
    }
    // Omega Flowey's three pairs of pipe rings: up to 32 turned links each, on sines of siner, one
    // ring lit when its soul acts (flash). The debug keys stay in the bytecode.
    template <int Ring> [[gnu::noinline]] bool battle_flowey_pipes(const InstancePtr &self) {
        constexpr int links = Ring == 1 ? 10 : Ring == 2 ? 13 : 16;
        if (REGML_ENGINE_HAS_ANY("siner", "op", "flash", "frozen", "blend2", "i", "offx", "offy", "offs", "offv", "offx2",
                                 "offy2", "offs2", "offv2", "magicfactor", "magicfactor2", "magicfactor3"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"siner", "op", "flash", "frozen", "blend2"};
        Value **const s = bvars(*self, names);
        const auto debug = native_global_number("debug"), rescued = native_global_number("soul_rescue");
        if (!s || !debug || !rescued || !blook(cv) || bcmp(*debug, 1, 3) || bv(s[4]) < 0)
            return false;
        std::array<double, 3> magic{};
        if constexpr (Ring == 2) {
            static constexpr std::array<const char *, 3> factors{"magicfactor", "magicfactor2", "magicfactor3"};
            for (std::size_t k = 0; k < 3; ++k) {
                const auto found = self->vars.find(factors[k]);
                if (found == self->vars.end() || !native_plain(found->second))
                    return false;
                magic[k] = value_number(found->second);
            }
        }
        if (bcmp(bv(s[3]), 0, 3))
            native_add_int(*s[0], 1);
        if (bcmp(bv(s[2]), 0, 3)) {
            *s[4] = std::int32_t{0xffffff};
            *cv.image_blend = std::int32_t{0xffffff};
        }
        if (const bool one = bcmp(bv(s[2]), 1, 3); one || bcmp(bv(s[2]), 2, 3)) {
            // An ellipse behind it in the soul's colour, half dark (two colours, their average).
            const double glow = std::sin(bv(s[0]) / 3), cx = bv(cv.x), cy = bv(cv.y), away = bv(s[1]);
            if constexpr (Ring == 1)
                bcolor(65535);
            balpha(glow / 2);
            Canvas &lit = builtin_prologue();
            const auto halo = [&](unsigned color, double x1, double y1, double x2) {
                lit.color((((color >> 16) & 255) / 2) << 16 | (((color >> 8) & 255) / 2) << 8 | (color & 255) / 2);
                assets.draw_ellipse(lit, x1, y1, x2, cy - 40, false);
                lit.color(draw_color);
            };
            std::int32_t tint = 0;
            if constexpr (Ring == 1) {
                one ? halo(16776960, cx - 70, cy + 50, cx + 30) : halo(4235519, cx + away + 70, cy + 50, cx + away - 30);
                tint = one ? brgb(100 - glow * 100, 230, 255) : brgb(230, 180, 100 - glow * 100);
            } else if constexpr (Ring == 2) {
                one ? halo(16711680, cx - 85, cy + 40, cx + 85) : halo(16711935, cx - 105 + away, cy + 40, cx + 85 + away);
                tint = one ? brgb(120 - glow / 2 * 100, 120 - glow / 2 * 100, 255) : brgb(230, 100 - glow * 100, 200);
            } else {
                one ? halo(32768, cx - 45, cy + 40, cx + 45) : halo(65535, cx - 45 + away, cy + 40, cx + 45 + away);
                tint = one ? brgb(100 - glow * 100, 255, 100 - glow * 100) : brgb(230, 230, 130 - glow * 120);
            }
            balpha(1);
            *(one ? cv.image_blend : s[4]) = tint;
        }
        const unsigned blends[2]{static_cast<unsigned>(bv(cv.image_blend)), static_cast<unsigned>(bv(s[4]))};
        const double x = bv(cv.x), y = bv(cv.y), t = bv(s[0]), op = bv(s[1]), frame = bv(cv.image_index);
        const int sprite = static_cast<int>(bv(cv.sprite_index));
        const bool alive[2]{bcmp(*rescued, Ring == 1 ? 1 : Ring == 2 ? 3 : 5, 1), bcmp(*rescued, Ring == 1 ? 2 : Ring == 2 ? 4 : 6, 1)};
        // What does not change from frame to frame: each link's place in its ring.
        static std::array<double, 3 * links> place;
        static bool placed = false;
        if (!placed) {
            placed = true;
            for (int i = 0; i < links; ++i) {
                double *const p = &place[static_cast<std::size_t>(3 * i)];
                if constexpr (Ring == 1)
                    p[0] = std::sin((i - 45) / 3.0) * 60, p[1] = std::cos((i - 45) / 3.0) * 50;
                else if constexpr (Ring == 2)
                    p[0] = std::sin((i - 49) / 3.0) * 85, p[1] = std::cos((i - 3) / 2.2000000000000002) * 40,
                    p[2] = std::sin(i / 5.0) * 0.29999999999999999;
                else
                    p[0] = std::sin((i - 34) / 3.0) * 45, p[1] = std::cos((i - 34) / 3.0) * 40;
            }
        }
        std::array<double, links> wave, swell;
        for (int i = 0; i < links; ++i) {
            const auto k = static_cast<std::size_t>(i);
            wave[k] = std::cos((i + t) / 6);
            const double grown = std::sin((t + i * 4) / 6) * 2;
            swell[k] = bcmp(grown, 1, 6) ? (grown - 1) / 3 : 0;
        }
        Canvas &target = builtin_prologue();
        double px = 0, py = 0, ps = 0, pv = 0;
        for (int side = 0; side < 2; ++side) {
            for (int i = 0; i < links; ++i) {
                const auto k = static_cast<std::size_t>(i);
                const double *const p = &place[3 * k];
                const double mirror = side ? -1 : 1;
                px = side ? x - p[0] : x + p[0];
                ps = swell[k];
                double lift = 8, sx = 1, sy = 1;
                if constexpr (Ring == 1) {
                    px = side ? px + i * 2 : px - i * 2;
                    pv = side ? i * -20 + 150 : i * 20 + 30;
                    if (!alive[side])
                        lift = 4, ps = 0;
                    sx = sy = 1 + ps;
                } else if constexpr (Ring == 2) {
                    if (!side)
                        pv = i > 7 ? i * -22 - 310 : i > 5 ? i * -20 - 310 : i * -12 - 330;
                    else
                        pv = i > 7 ? i * 20 + magic[2] : i > 5 ? i * 30 + magic[1] : i * 12 + magic[0];
                    sx = alive[side] ? mirror * (1 + ps) : mirror;
                    sy = alive[side] ? 1 + ps - p[2] : 1;
                } else {
                    pv = side ? i * -20 - 50 : i * 20 + 50;
                    sx = sy = alive[side] ? 1 + ps : 1;
                }
                if (side)
                    px += op;
                py = y + p[1] + wave[k] * lift;
                bsprite(target, sprite, frame, px, py, sx, sy, pv, alive[side] ? blends[side] : 8421504u);
            }
            auto &vars = self->vars;
            vars[side ? "offx2" : "offx"] = px;
            vars[side ? "offy2" : "offy"] = py;
            vars[side ? "offs2" : "offs"] = ps;
            if constexpr (Ring == 2)
                vars[side ? "offv2" : "offv"] = pv;
        }
        self->vars["i"] = std::int32_t{links};
        return true;
    }

    // Omega Flowey's body: a few pictures each, swaying on sines of siner. frozen is 0, or 4 while
    // his file is loaded; other values shake a part at random, which stays in the bytecode, as do
    // the eyes and the mouth while they attack (con) and the debug keys.
    bool bflowey_idle(double frozen) const { return bcmp(frozen, 0, 3) || bcmp(frozen, 4, 3); }
    [[gnu::noinline]] bool battle_flowey_stalk(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "growth", "ssx", "ssy"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"siner", "frozen", "growth", "ssx", "ssy", "image_speed"};
        Value **const s = bvars(*self, names);
        if (!s || !blook(cv))
            return false;
        const bool moving = bcmp(bv(s[1]), 0, 3);
        if (moving)
            native_add_int(*s[0], 1);
        const double t = bv(s[0]), xs = bv(cv.image_xscale);
        const double growth = 1 + std::cos(t / 5) * 0.01, ssx = std::sin(t / 3) * 2 * xs, ssy = std::cos(t / 3) * 2;
        *s[2] = growth;
        *s[3] = ssx;
        *s[4] = ssy;
        *s[5] = std::int32_t{moving ? 3 : 1};
        bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x) - ssx, bv(cv.y) + ssy, xs,
                growth, 0, static_cast<unsigned>(bv(cv.image_blend)));
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_bgpipe(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "msin", "ysin", "growth", "msin2", "ysin2", "growth2", "msin3", "ysin3",
                                 "growth3", "blend3"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 12> names{"siner", "frozen", "msin", "ysin", "growth", "msin2", "ysin2",
                                                            "growth2", "msin3", "ysin3", "growth3", "blend3"};
        std::array<Value *, 12> s;
        if (!bfind(*self, names, s))
            return false;
        if (!blook(cv) || bv(cv.image_blend) != 0xffffff)
            return false;
        if (bcmp(bv(s[1]), 0, 3))
            native_add_int(*s[0], 1);
        const double t = bv(s[0]), x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale), frame = bv(cv.image_index);
        const int sprite = static_cast<int>(bv(cv.sprite_index));
        const double v[9]{std::sin(t / 9) * 2,  std::cos(t / 8), std::sin(t / 7) * 0.012,
                          std::sin(t / 10) * 1.5, std::cos(t / 9) * 0.80000000000000004, std::sin(t / 8) * 0.01,
                          std::sin(t / 11), std::cos(t / 10) * 0.5, std::sin(t / 9) * 0.0050000000000000001};
        for (int k = 0; k < 9; ++k)
            *s[static_cast<std::size_t>(2 + k)] = v[k];
        *s[11] = std::int32_t{0x999999}; // merge_color(white, black, 0.4)
        Canvas &target = builtin_prologue();
        bsprite(target, sprite, frame, x + (v[6] - 60) * xs, y + v[7] - 20, v[8] + xs, 1, 0, 0x999999);
        bsprite(target, sprite, frame, x + (v[3] - 40) * xs, y + v[4] - 10, v[5] + xs, 1, 0, 0x999999);
        bsprite(target, sprite, frame, x + v[0] * xs, y + v[1], v[2] + xs, 1);
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_vines(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "growth", "growth2", "growth3", "ssx", "ssx2", "ssx3"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"siner", "frozen", "growth", "growth2", "growth3", "ssx", "ssx2", "ssx3"};
        Value **const s = bvars(*self, names);
        if (!s || !blook(cv))
            return false;
        if (bcmp(bv(s[1]), 0, 3))
            native_add_int(*s[0], 1);
        const double t = bv(s[0]), x = bv(cv.x), y = bv(cv.y), xs = bv(cv.image_xscale), frame = bv(cv.image_index);
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        const double c6 = std::cos(t / 6);
        const double v[6]{1 + std::sin(t / 6) * 0.050000000000000003, 1 + c6 * 0.050000000000000003,
                          1 - std::sin(t / 7) * 0.050000000000000003, std::sin(t / 4) * 2 * xs, std::sin(t / 5) * xs, c6 * 0.5 * xs};
        for (int k = 0; k < 6; ++k)
            *s[2 + k] = v[k];
        Canvas &target = builtin_prologue();
        bsprite(target, 2298, frame, x - v[5] + 20, y, xs, v[2], 0, blend);
        bsprite(target, 2297, frame, x - v[4] - 20, y, xs, v[1], 0, blend);
        bsprite(target, 2296, frame, x - v[3], y, xs, v[0], 0, blend);
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_arm(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "desperate", "acon", "growth", "ssx", "ssy", "xr"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"siner", "frozen", "desperate", "acon", "growth", "ssx", "ssy", "xr"};
        Value **const s = bvars(*self, names);
        if (!s || !blook(cv) || !bcmp(bv(s[3]), 0, 3))
            return false;
        const bool wild = bcmp(bv(s[2]), 1, 3);
        if (!wild && !bcmp(bv(s[2]), 0, 3))
            return false;
        if (bcmp(bv(s[1]), 0, 3))
            *s[0] = bv(s[0]) + (wild ? 1.2 : 0.80000000000000004);
        const double t = bv(s[0]), xs = bv(cv.image_xscale), y = bv(cv.y);
        const double growth = 1 + std::cos(t / 6) * 0.029999999999999999, ssx = std::sin(t / 3) * (wild ? 5 : 4) * xs,
                     ssy = std::cos(t / 3) * (wild ? 8 : 4);
        *s[4] = growth;
        *s[5] = ssx;
        *s[6] = ssy;
        bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x) - ssx,
                wild ? y + ssy + 2 : y + ssy, xs, growth, 0, static_cast<unsigned>(bv(cv.image_blend)));
        *s[7] = -xs;
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_flesh(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "desperate"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"siner", "frozen", "desperate"};
        Value **const s = bvars(*self, names);
        if (!s || !blook(cv) || bv(s[0]) < 1)
            return false;
        const bool wild = bcmp(bv(s[2]), 1, 3);
        if (!wild && !bcmp(bv(s[2]), 0, 3))
            return false;
        if (bcmp(bv(s[1]), 0, 3))
            *s[0] = bv(s[0]) + 1.2;
        if (!wild)
            *s[0] = bv(s[0]) - 0.20000000000000001;
        const double t = bv(s[0]), x = bv(cv.x), y = bv(cv.y), s2 = std::sin(t / 2);
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        Canvas &target = builtin_prologue();
        bsprite(target, static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), x, y + s2 * 3, 1, 1, 0, blend);
        bsprite(target, 2260, t / 8, x + 32, y + (wild ? 14 : 12) + s2 * (wild ? 7 : 6), 1, 1, 0, blend);
        return true;
    }
    // An eye about to shoot (con 3 or 10): its three colours turn round, on siner2.
    bool bflowey_lit(Instance &self, double con, std::array<Value *, 4> &glow) {
        if (!bcmp(con, 3, 3) && !bcmp(con, 10, 3))
            return false;
        static constexpr std::array<const char *, 4> names{"siner2", "gr", "grgr", "grgrgr"};
        if (REGML_ENGINE_HAS_ANY("siner2", "gr", "grgr", "grgrgr") || !bfind(self, names, glow))
            return false;
        const double t = bv(glow[0]) + 1.2;
        *glow[0] = t;
        std::array<double, 9> wave;
        for (int k = 0; k < 9; ++k)
            wave[static_cast<std::size_t>(k)] = 170 + std::sin((t + k) / 2) * 70;
        *glow[1] = brgb(wave[0], wave[3], wave[6]);
        *glow[2] = brgb(wave[1], wave[4], wave[7]);
        *glow[3] = brgb(wave[2], wave[4], wave[8]);
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_flipeye(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "desperate", "con", "md", "grgrgrgr", "op"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 7> names{"siner", "frozen", "desperate", "con", "md", "grgrgrgr", "op"};
        Value **const s = bvars(*self, names);
        const auto debug = native_global_number("debug");
        if (!s || !blook(cv) || !debug || bcmp(*debug, 1, 3) || bv(s[5]) < 0)
            return false;
        std::array<Value *, 4> glow{};
        const bool lit = bflowey_lit(*self, bv(s[3]), glow);
        if (!lit && (!bcmp(bv(s[3]), 0, 3) || !bcmp(bv(s[4]), 0, 3) || !bflowey_idle(bv(s[1]))))
            return false;
        const bool wild = bcmp(bv(s[2]), 1, 3), calm = bcmp(bv(s[2]), 0, 3);
        if (lit) {
            *s[4] = std::int32_t{1};
            if (wild && bcmp(bv(s[1]), 0, 3))
                *s[0] = bv(s[0]) + 0.5;
        } else if (bcmp(bv(s[1]), 0, 3)) {
            native_add_int(*s[0], 1);
            if (wild)
                *s[0] = bv(s[0]) + 0.5;
        }
        *s[6] = std::int32_t{126};
        const double t = bv(s[0]), x = bv(cv.x), y = bv(cv.y), frame = bv(cv.image_index), k = 0.80000000000000004;
        const double s3 = std::sin(t / 3), c3 = std::cos(t / 3), s4 = std::sin(t / 4) * 2, s2 = std::sin(t / 2) * 4;
        const auto blend = static_cast<unsigned>(bv(cv.image_blend)), rim = static_cast<unsigned>(bv(s[5]));
        Canvas &target = builtin_prologue();
        for (int side = 0; side < 2; ++side) {
            const double m = side ? -1 : 1, at = side ? x + 126 : x;
            bsprite(target, 2272, frame, at, y + c3 * 2, m * k, k, m * s4, rim);
            bsprite(target, 2269, frame, side ? x + 5 + 126 : x - 5, y + c3 * 3, m, 1, s4, rim);
            if (lit) {
                const double w = side ? c3 * 0.40000000000000002 : s3 * 0.40000000000000002;
                bsprite(target, 2275, frame, at, -4 + y + s3 * 2, m * k, k, m * s2, static_cast<unsigned>(bv(glow[3])));
                bsprite(target, 2279, frame, at, -6 + y + s3 * 4, m * k, k, m * s2, static_cast<unsigned>(bv(glow[2])));
                bsprite(target, 2277, frame, at, -5 + y + s3 * 2, side ? -1 + w : k - w, 1 - w, 0, static_cast<unsigned>(bv(glow[1])));
                bsprite(target, 2271, frame, at, y + c3 * 2, m * k, k, m * s4, blend);
                continue;
            }
            bsprite(target, 2274, frame, at, -4 + y + s3 * 2, m * k, k, m * s2, blend);
            bsprite(target, 2278, frame, at, -6 + y + s3 * 4, m * k, k, m * s2, blend);
            if (calm) {
                const double w = side ? c3 * 0.40000000000000002 : s3 * 0.40000000000000002;
                bsprite(target, 2276, frame, at, -5 + y + s3 * 2, side ? -1 + w : k - w, 1 - w, 0, blend);
            } else if (wild) {
                const double w = side ? c3 * 0.29999999999999999 : s3 * 0.29999999999999999, full = side ? 0.90000000000000002 : k;
                bsprite(target, 2276, frame, at, -5 + y + s3 * 2.5, side ? -full + w : full - w, full - w, 0, blend);
            }
            bsprite(target, 2271, frame, at, y + c3 * 2, m * k, k, m * s4, blend);
        }
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_lefteye(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "frozen", "desperate", "con", "md", "op", "rot", "rotx", "roty"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 9> names{"siner", "frozen", "desperate", "con", "md", "op", "rot", "rotx", "roty"};
        std::array<Value *, 9> s;
        if (!bfind(*self, names, s))
            return false;
        const auto debug = native_global_number("debug");
        if (!blook(cv) || !debug || bcmp(*debug, 1, 3))
            return false;
        std::array<Value *, 4> glow{};
        const bool lit = bflowey_lit(*self, bv(s[3]), glow);
        if (!lit && (!bcmp(bv(s[3]), 0, 3) || !bcmp(bv(s[4]), 0, 3) || !bflowey_idle(bv(s[1]))))
            return false;
        const double mood = bv(s[2]);
        if (lit) {
            *s[4] = std::int32_t{1};
        } else if (bcmp(bv(s[1]), 0, 3)) {
            native_add_int(*s[0], 1);
            if (bcmp(mood, 1, 3))
                *s[0] = bv(s[0]) + 0.10000000000000001;
        }
        const double t = bv(s[0]), x = bv(cv.x), y = bv(cv.y), frame = bv(cv.image_index);
        const double rot = std::sin(t / 3) * 4, rotx = std::sin(t / 4) * 3, roty = std::cos(t / 4) * 3;
        *s[5] = std::int32_t{250};
        *s[6] = rot;
        *s[7] = rotx;
        *s[8] = roty;
        const double s2 = std::sin(t / 2), c2 = std::cos(t / 2), ey = y + roty;
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        const bool wide = bcmp(mood, 0, 3) || bcmp(mood, 1, 3), small = bcmp(mood, 2, 3);
        Canvas &target = builtin_prologue();
        if (lit) {
            const auto ball = static_cast<unsigned>(bv(glow[2])), pupil = static_cast<unsigned>(bv(glow[1]));
            const double far = x + 250, a = s2 * 0.20000000000000001, b = c2 * 0.20000000000000001;
            bsprite(target, 2266, frame, x + rotx * 2 - 2, ey, 1, 1, rot, ball);
            bsprite(target, 2268, frame, x + rotx * 2.5 - 2, ey, 1 - a, 1 - a, rot, pupil);
            bsprite(target, 2262, frame, x + rotx, ey, 1, 1, rot, blend);
            bsprite(target, 2266, frame, far - rotx * 2 + 2, ey, -1, 1, -rot, ball);
            bsprite(target, 2268, frame, far - rotx * 2.5 + 2, ey, -1 + b, 1 - b, -rot, pupil);
            bsprite(target, 2262, frame, far - rotx, ey, -1, 1, -rot, blend);
            return true;
        }
        bsprite(target, 2265, frame, x + rotx * 2 - 2, ey, 1, 1, rot, blend);
        if (wide)
            bsprite(target, 2267, frame, x + rotx * 2.5 - 2, ey, 1 - s2 * 0.20000000000000001, 1 - s2 * 0.20000000000000001, rot, blend);
        else if (small)
            bsprite(target, 2267, frame, x + rotx * 3 - 2, ey, 0.59999999999999998 - s2 * 0.29999999999999999,
                    0.59999999999999998 - s2 * 0.29999999999999999, rot, blend);
        bsprite(target, 2262, frame, x + rotx, ey, 1, 1, rot, blend);
        const double right = x + 250;
        bsprite(target, 2265, frame, right - rotx * 2 + 2, ey, -1, 1, -rot, blend);
        if (wide)
            bsprite(target, 2267, frame, right - rotx * 2.5 + 2, ey, -1 + c2 * 0.20000000000000001, 1 - c2 * 0.20000000000000001, -rot,
                    blend);
        else if (small)
            bsprite(target, 2267, frame, right - rotx * 3 + 2, ey, -0.59999999999999998 + c2 * 0.29999999999999999,
                    0.59999999999999998 - c2 * 0.29999999999999999, -rot, blend);
        bsprite(target, 2262, frame, right - rotx, ey, -1, 1, -rot, blend);
        return true;
    }
    [[gnu::noinline]] bool battle_flowey_mouth(const InstancePtr &self) {
        if (!native_ossafe_fill_ok ||
            REGML_ENGINE_HAS_ANY("siner", "frozen", "desperate", "con", "mode", "onoff", "anim", "op", "rotbonus", "xbonus", "ybonus",
                                 "laugh", "laughtimer"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 13> names{"siner", "frozen", "desperate", "con", "mode", "onoff", "anim",
                                                            "op", "rotbonus", "xbonus", "ybonus", "laugh", "laughtimer"};
        std::array<Value *, 13> s;
        if (!bfind(*self, names, s))
            return false;
        const auto debug = native_global_number("debug");
        if (!blook(cv) || !debug || bcmp(*debug, 1, 3) || !bcmp(bv(s[3]), 0, 3) || bv(s[6]) < 0)
            return false;
        const double mode = bv(s[4]), x = bv(cv.x), y = bv(cv.y), frame = bv(cv.image_index);
        const int gape = bcmp(mode, 0, 3) ? 0 : bcmp(mode, 1, 3) ? 1 : bcmp(mode, 2, 3) ? 2 : -1;
        const bool wild = bcmp(bv(s[2]), 1, 3), calm = bcmp(bv(s[2]), 0, 3);
        if (gape < 0 || (!wild && !calm))
            return false;
        native_add_int(*s[5], 1);
        if (bcmp(bv(s[5]), 3, 6))
            *s[5] = std::int32_t{0};
        bcolor(0);
        if (!bfirst(1645, self)) {
            const double side = gape == 0 ? 0 : gape == 1 ? 10 : 18;
            native_ossafe_fill(builtin_prologue(), x - side, y + 8, x + 60 + side, y + 110);
        }
        if (bcmp(bv(s[1]), 0, 3)) {
            native_add_int(*s[0], 1);
            if (wild)
                *s[0] = bv(s[0]) + 0.40000000000000002;
            *s[6] = bv(s[6]) + 0.25;
        }
        *s[7] = std::int32_t{60};
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        Canvas &target = builtin_prologue();
        bsprite(target, 2283, frame, x + 10, y, 1, 1, 0, blend, bv(cv.image_alpha));
        const auto move = [&](std::size_t k, bool go, std::int32_t by) {
            if (go)
                native_add_int(*s[k], by);
        };
        if (gape == 0) {
            for (const auto &[k, by] : {std::pair<std::size_t, std::int32_t>{8, 5}, std::pair<std::size_t, std::int32_t>{9, 2}}) {
                if (bcmp(bv(s[k]), 0, 6))
                    native_add_int(*s[k], -by);
                else
                    *s[k] = std::int32_t{0};
            }
            *s[10] = std::int32_t{0};
        } else {
            move(10, bcmp(bv(s[10]), gape == 1 ? -4 : -8, 6), gape == 1 ? -2 : -4);
            move(9, bcmp(bv(s[9]), 6, 1), 2);
            move(8, bcmp(bv(s[8]), gape == 1 ? 15 : 24, 1), gape == 1 ? 5 : 8);
        }
        const double t = bv(s[0]), turn = bv(s[8]), xb = bv(s[9]), yb = bv(s[10]);
        const double s2 = std::sin(t / 2), c2 = std::cos(t / 2), s4 = std::sin(t / 4), sway = s2 * (wild ? 4 : 3);
        const double tall = 1 + s4 * (wild ? 0.059999999999999998 : 0.029999999999999999),
                     tall2 = 1 + s4 * (wild ? 0.050000000000000003 : 0.029999999999999999), by = y + c2;
        bsprite(target, 2280, frame, x + sway - 20 + xb, by - 5 + yb, 1, tall, 0 - c2 - turn, blend);
        bsprite(target, 2281, frame, x + sway + xb, by + yb, 1, tall2, 0 - c2 - turn, blend);
        bsprite(target, 2280, frame, x - sway + 60 + 20 - xb, by - 5 + yb, -1, tall, c2 + turn, blend);
        bsprite(target, 2281, frame, x + 60 - sway - xb, by + yb, -1, tall2, c2 + turn, blend);
        const double lip = 1 + s4 * 0.029999999999999999, teeth = bv(s[6]);
        bsprite(target, 2282, teeth, x + s2 * 3 - 5 + xb, y - 10, 1, lip, c2, blend);
        bsprite(target, 2282, teeth, x + 60 - s2 * 3 + 5 - xb, y - 10, -1, lip, c2, blend);
        if (bcmp(bv(s[11]), 1, 3)) {
            *s[0] = std::int32_t{0};
            native_add_int(*s[12], 1);
            static constexpr std::int8_t laugh[8][3]{{}, {-3, -1, 0}, {6, 2, -1}, {18, 4, -3}, {20, 6, -4}, {12, 4, -3}, {6, 2, -2}, {0, 0, 0}};
            for (int k = 1; k < 8; ++k)
                if (bcmp(bv(s[12]), k, 3))
                    for (int j = 0; j < 3; ++j)
                        *s[static_cast<std::size_t>(8 + j)] = std::int32_t{laugh[k][j]};
            if (bcmp(bv(s[12]), 6, 3))
                *s[12] = std::int32_t{1};
        }
        return true;
    }
    // The room's backgrounds fade and drift (background_alpha[i], background_x[i]).
    [[gnu::noinline]] bool battle_flowey_back(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "siner2", "i"))
            return false;
        self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"siner", "siner2", "i"};
        Value **const s = bvars(*self, names);
        if (!s)
            return false;
        std::array<Value *, 8> alpha, x;
        for (int k = 0; k < 8; ++k) {
            const auto slot = static_cast<std::size_t>(k);
            alpha[slot] = legacy_background_ref(k, 9);
            x[slot] = legacy_background_ref(k, 3);
            if (!bplain({alpha[slot], x[slot]}))
                return false;
        }
        const double t = bv(s[0]);
        for (std::size_t k = 0; k < 8; ++k) {
            const double wave = std::sin((t + static_cast<double>(k)) / 8);
            *alpha[k] = 0.5 + wave * 0.40000000000000002;
            *x[k] = bv(x[k]) + wave;
        }
        *s[1] = t + 7;
        *s[2] = std::int32_t{8};
        native_add_int(*s[0], 1);
        return true;
    }
    // The two flashing lines where a vine will strike, but for the frame it does.
    [[gnu::noinline]] bool battle_flowey_vinemark(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("active", "onoff", "nowtime", "maxtime", "xxl", "yyl"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 6> names{"active", "onoff", "nowtime", "maxtime", "xxl", "yyl"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y, cv.direction}) || !bcmp(bv(s[0]), 1, 3) || bcmp(bv(s[2]) + 1, bv(s[3]), 6))
            return false;
        native_add_int(*s[1], 1);
        if (bcmp(bv(s[1]), 2, 6))
            *s[1] = std::int32_t{0};
        static constexpr std::array<unsigned, 3> colors{255, 4235519, 65535};
        for (int k = 0; k < 3; ++k)
            if (bcmp(bv(s[1]), k, 3))
                bcolor(colors[static_cast<std::size_t>(k)]);
        const double angle = bv(cv.direction) * 3.141592653589793 / 180, x = bv(cv.x), y = bv(cv.y);
        const double dx = 600 * std::cos(angle), dy = -600.0 * std::sin(angle);
        *s[4] = dx;
        *s[5] = dy;
        Canvas &target = builtin_prologue();
        assets.draw_line(target, x - 8, y, x + dx - 8, y + dy, 2);
        assets.draw_line(target, x + 8, y, x + dx + 8, y + dy, 2);
        native_add_int(*s[2], 1);
        return true;
    }
    // The knives of the cyan soul's turn: a lattice of them moving and turning with one object,
    // wrapped round the room (type 0), shaking at the end of it (type 2).
    [[gnu::noinline]] bool battle_sixknife(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("type", "relx", "rely", "inita", "shake", "x", "y", "image_angle"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 5> names{"type", "relx", "rely", "inita", "shake"};
        Value **const s = bvars(*self, names);
        const Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (!s || !blook(cv) || !bplain({room_w, room_h}))
            return false;
        const bool shaking = bcmp(bv(s[0]), 2, 3);
        if (!shaking && !bcmp(bv(s[0]), 0, 3))
            return false;
        double x = bv(cv.x), y = bv(cv.y);
        if (const InstancePtr hub = bfirst(1632, self)) {
            const auto &at = hub->ensure_cached_vars();
            if (!bplain({at.x, at.y, at.image_angle}))
                return false;
            x = bv(s[1]) + bv(at.x);
            y = bv(s[2]) + bv(at.y);
            *cv.image_angle = bv(at.image_angle) + bv(s[3]);
        }
        const double width = bsprite_width(cv), across = width * 7, down = width * 6;
        const auto shift = [&](double &place, std::size_t kept, double by) {
            place += by;
            *s[kept] = bv(s[kept]) + by;
        };
        if (bcmp(y, bv(room_h) + 60, 6))
            shift(y, 2, -down);
        if (bcmp(y, -60, 1))
            shift(y, 2, down);
        if (bcmp(x, bv(room_w) + 60, 6))
            shift(x, 1, -across);
        if (bcmp(x, -60, 1))
            shift(x, 1, across);
        if (shaking) {
            const double shake = bv(s[4]) + 0.20000000000000001;
            *s[4] = shake;
            for (double *place : {&x, &y}) {
                const double more = canonical_double(random) * shake, less = canonical_double(random) * shake;
                *place += more - less;
            }
        }
        *cv.x = x;
        *cv.y = y;
        native_geometry_write(*self);
        return true;
    }
    // His bullets. Those of a saved file stay, unseen, until it is loaded: over 200 of them.
    [[gnu::noinline]] bool battle_eyeshot(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("size", "image_angle", "image_xscale", "image_yscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 1> names{"size"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.image_angle, cv.image_xscale, cv.image_yscale}))
            return false;
        native_add_int(*cv.image_angle, 10);
        if (bcmp(bv(s[0]), 1, 1))
            *s[0] = bv(s[0]) + 0.10000000000000001;
        *cv.image_xscale = *s[0];
        *cv.image_yscale = *s[0];
        native_geometry_write(*self);
        return true;
    }
    [[gnu::noinline]] bool battle_spinbullet(const InstancePtr &self) {
        auto &cv = self->ensure_cached_vars();
        if (REGML_ENGINE_HAS_ANY("image_angle") || !bplain({cv.image_angle}))
            return false;
        native_add_int(*cv.image_angle, 30);
        native_geometry_write(*self);
        return true;
    }

    // The vines that shoot across: they grow, wait and fade. Those of a saved file stay as well.
    [[gnu::noinline]] bool battle_gigavine(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("active", "con", "memorymode", "image_xscale", "image_blend", "image_alpha", "visible", "alarm"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"active", "con", "memorymode"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.image_xscale, cv.image_alpha, cv.alarm[4]}))
            return false;
        if (!bcmp(bv(s[0]), 1, 3))
            return true;
        if (bcmp(bv(cv.image_xscale), 1, 1)) {
            const double grown = bv(cv.image_xscale) + 0.080000000000000002;
            *cv.image_xscale = grown;
            native_geometry_write(*self);
            if (bcmp(grown, 0.20000000000000001, 6))
                *cv.visible = std::int32_t{1};
        } else if (bcmp(bv(s[1]), 0, 3)) {
            *cv.image_xscale = std::int32_t{1};
            native_geometry_write(*self);
            *s[1] = std::int32_t{2};
            *cv.alarm[4] = std::int32_t{10};
        }
        if (bcmp(bv(s[1]), 3, 3)) {
            *s[1] = std::int32_t{4};
            *cv.alarm[4] = std::int32_t{3};
        }
        if (bcmp(bv(s[1]), 4, 3)) {
            const double pale = 160 + bv(cv.alarm[4]) * 23.333333333333332;
            *cv.image_blend = brgb(255, pale, pale);
        }
        if (bcmp(bv(s[1]), 5, 3)) {
            const double alpha = bv(cv.image_alpha) - 0.20000000000000001;
            *cv.image_alpha = alpha;
            if (bcmp(alpha, 0.10000000000000001, 1)) {
                const bool saved = bcmp(bv(s[2]), 1, 3);
                if (saved) {
                    *cv.visible = std::int32_t{0};
                    *s[0] = std::int32_t{0};
                } else if (bcmp(bv(s[2]), 0, 3)) {
                    bdestroy(self);
                }
            }
        }
        return true;
    }
    // The flies his venus trap swallows: they turn the way they go and shrink near its mouth.
    [[gnu::noinline]] bool battle_floweyfly(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("parent", "finish", "sd", "sider", "x", "y", "hspeed", "image_xscale", "image_yscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 3> names{"parent", "finish", "sd"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.x, cv.y, cv.hspeed, cv.image_xscale, cv.image_yscale}))
            return false;
        const InstancePtr parent = bfirst(static_cast<int>(bv(s[0])), self);
        if (!parent)
            return false;
        const auto &at = parent->ensure_cached_vars();
        const auto side = parent->vars.find("sider");
        if (side == parent->vars.end() || !native_plain(side->second) || !bplain({at.x, at.y}))
            return false;
        const double h = bv(cv.hspeed), to_x = bv(at.x), to_y = bv(at.y) + 110;
        double xs = bv(cv.image_xscale);
        bool scaled = false;
        if ((bcmp(h, 0, 6) && bcmp(xs, 0, 1)) || (bcmp(h, 0, 1) && bcmp(xs, 0, 6))) {
            xs = -xs;
            *cv.image_xscale = xs;
            scaled = true;
        }
        const double sider = value_number(side->second);
        const bool left = bcmp(sider, 0, 3), right = bcmp(sider, 1, 3);
        bool finish = (left && bcmp(bv(cv.x), to_x, 1)) || (right && bcmp(bv(cv.x), to_x, 6));
        *s[2] = side->second;
        if (left || right) {
            const auto b = bounds(*self);
            const double px = left ? to_x + 70 : to_x - 70;
            const double dx = std::max({b.left - px, 0.0, px - b.right}), dy = std::max({b.top - to_y, 0.0, to_y - b.bottom});
            if (dx < 81 && dy < 81 && bcmp(std::hypot(dx, dy), 80, 1)) {
                xs *= 0.75;
                *cv.image_xscale = xs;
                *cv.image_yscale = bv(cv.image_yscale) * 0.75;
                scaled = true;
            }
        }
        if (scaled)
            native_geometry_write(*self);
        if (bcmp(std::fabs(xs), 0.10000000000000001, 2))
            finish = true;
        *s[1] = std::int32_t{finish};
        if (finish) {
            const std::array<Value, 1> user{Value{std::int32_t{3}}};
            call_with_target(native_event_user_target, "event_user", user, parent, self);
            bdestroy(self);
        }
        return true;
    }
    // The trail of his breath's ball: each where the one before it was four frames ago.
    [[gnu::noinline]] bool battle_mouthtrail(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("nowsize", "size", "siner", "dont", "parent", "xprev4", "yprev4", "xprev3", "yprev3", "xprev2",
                                 "yprev2", "x", "y", "xprevious", "yprevious", "image_xscale", "image_yscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 11> names{"nowsize", "size", "siner", "dont", "parent", "xprev4",
                                                            "yprev4", "xprev3", "yprev3", "xprev2", "yprev2"};
        std::array<Value *, 11> s;
        if (!bfind(*self, names, s) || !bcmp(bv(s[3]), 0, 3) || !bplain({cv.xprevious, cv.yprevious}))
            return false;
        const InstancePtr parent = bfirst(static_cast<int>(bv(s[4])), self);
        if (!parent)
            return false;
        const auto px = parent->vars.find("xprev4"), py = parent->vars.find("yprev4");
        if (px == parent->vars.end() || py == parent->vars.end() || !native_plain(px->second) || !native_plain(py->second))
            return false;
        if (bcmp(bv(s[0]), bv(s[1]), 1))
            *s[0] = bv(s[0]) + 0.10000000000000001;
        if (bcmp(bv(s[0]), bv(s[1]), 6))
            *s[0] = *s[1];
        const double size = bv(s[0]) + std::sin(bv(s[2]) / 6) * 0.10000000000000001;
        *cv.image_xscale = size;
        *cv.image_yscale = size;
        *s[5] = *s[7];
        *s[6] = *s[8];
        *s[7] = *s[9];
        *s[8] = *s[10];
        *s[9] = *cv.xprevious;
        *s[10] = *cv.yprevious;
        *cv.x = px->second;
        *cv.y = py->second;
        native_geometry_write(*self);
        native_add_int(*s[2], 1);
        return true;
    }
    // The orange soul's line of thirty turning stars, and what it does to the heart that touches it.
    [[gnu::noinline]] bool battle_sixshoe(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("siner", "type", "starx", "ioff", "stsp", "i", "stary"))
            return false;
        static constexpr std::array<const char *, 7> names{"siner", "type", "starx", "ioff", "stsp", "i", "stary"};
        Value **const s = bvars(*self, names);
        const Value *const room_w = engine_ref(battle_refs[2], "room_width");
        const InstancePtr heart = bfirst(1587, self);
        if (!s || !heart || !bplain({room_w}))
            return false;
        auto &at = heart->ensure_cached_vars();
        const bool passing = bcmp(bv(s[1]), 0, 3), stopping = bcmp(bv(s[1]), 2, 3);
        if ((!passing && !stopping) || !bplain({at.y}))
            return false;
        native_add_int(*s[0], 1);
        if (passing) {
            *s[2] = bv(s[2]) - 8;
            if (bcmp(bv(s[2]), -80, 1)) {
                *s[2] = bv(s[2]) + 80;
                native_add_int(*s[3], 2);
            }
        } else {
            const double slower = bv(s[4]) - 0.20000000000000001;
            *s[4] = bcmp(slower, 0, 1) ? 0.0 : slower;
            *s[2] = bv(s[2]) - bv(s[4]);
        }
        const double t = bv(s[0]), x = bv(s[2]), y = bv(s[6]) + std::sin(t / 9) * 10, turn = t * 4 + bv(s[3]) * 16;
        Canvas &target = builtin_prologue();
        for (int i = 0; i < 30; ++i)
            bsprite(target, 2322, 0, x + i * 40, y, 2, 2, turn + i * 16);
        *s[5] = std::int32_t{30};
        const std::array<Value, 7> line{Value{std::int32_t{-20}}, Value{y}, Value{bv(room_w) + 20}, Value{y},
                                        Value{std::int32_t{1587}}, Value{std::int32_t{0}}, Value{std::int32_t{1}}};
        if (value_number(call_with_target(battle_touch_targets[0], "collision_line", line, self, InstancePtr{})) > 0.5)
            bevent(self, 1);
        if (heart->alive && bcmp(bv(at.y), y, 1)) {
            *at.y = y;
            native_geometry_write(*heart);
        }
        return true;
    }
    // The blue soul's rings of seven gloves turning about a centre, up to eighteen of them.
    [[gnu::noinline]] bool battle_sixglove(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("maxnum", "angspeed", "ourang", "radius", "siner", "slower", "spec", "i", "glove", "gloveang", "x", "y",
                                 "image_angle", "hspeed", "vspeed", "speed"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 8> names{"maxnum", "angspeed", "ourang", "radius", "siner", "slower", "spec", "i"};
        Value **const s = bvars(*self, names);
        const Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (!s || !bplain({cv.x, cv.y, cv.hspeed, cv.vspeed, cv.speed, cv.direction, room_w, room_h}))
            return false;
        const int count = static_cast<int>(bv(s[0]));
        constexpr int most = 16;
        const auto gloves = self->vars.find("glove"), angles = self->vars.find("gloveang");
        if (count < 1 || count > most || bv(s[0]) != count || gloves == self->vars.end() || angles == self->vars.end())
            return false;
        const double x = bv(cv.x), y = bv(cv.y), v = bv(cv.vspeed);
        const bool special = bcmp(bv(s[6]), 1, 3);
        // Leaving the room, by any side but the walls: the bytecode's.
        if (bcmp(y, 1000, 6) || (special && ((bcmp(y, bv(room_h), 6) && v > 0) || (bcmp(y, 0, 1) && v < 0))))
            return false;
        const auto *const held = std::get_if<ArrayPtr>(&angles->second);
        if (!held || !*held || held->use_count() > 1)
            return false;
        std::array<InstancePtr, most> glove;
        std::array<Value *, most> angle;
        for (int k = 0; k < count; ++k) {
            const auto n = static_cast<std::size_t>(k);
            const Value *const id = native_array_cell(gloves->second, k);
            angle[n] = native_array_cell(angles->second, k);
            if (!id || !native_plain(*id) || !angle[n] || !native_plain(*angle[n]))
                return false;
            glove[n] = bfirst(static_cast<int>(value_number(*id)), self);
        }
        const double t = bv(s[4]), step = 1.1000000000000001 + std::sin(t / 6) * 0.5, radius = bv(s[3]) + std::sin(t / 12) * 3,
                     base = bv(s[2]);
        *s[1] = step;
        *s[3] = radius;
        native_add_int(*s[4], 1);
        for (int k = 0; k < count; ++k) {
            const auto n = static_cast<std::size_t>(k);
            if (!glove[n])
                continue;
            const double turned = bv(angle[n]) + step, a = turned + base, rad = a * 3.141592653589793 / 180;
            *angle[n] = turned;
            auto &at = glove[n]->ensure_cached_vars();
            *at.x = x + radius * std::cos(rad);
            *at.y = y - radius * std::sin(rad);
            *at.image_angle = a;
            native_geometry_write(*glove[n]);
        }
        *s[7] = std::int32_t{count};
        for (const bool past : {bcmp(x, 0, 1), bcmp(x, bv(room_w), 6)})
            if (past) {
                motion_written(*self);
                *cv.hspeed = -bv(cv.hspeed);
                bvelocity(cv);
            }
        if (bcmp(bv(s[5]), 1, 3)) {
            motion_written(*self);
            *cv.speed = bcmp(bv(cv.speed), 0, 6) ? bv(cv.speed) - 0.050000000000000003 : 0.0;
            bturn(cv);
        }
        return true;
    }
    // The flames of his arms' throwers, drawn towards the heart.
    [[gnu::noinline]] bool battle_floweyflame(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("size", "rp", "x", "y", "hspeed", "vspeed", "friction", "direction", "image_angle", "image_xscale",
                                 "image_yscale", "image_index", "image_alpha", "image_blend"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"size", "rp"};
        Value **const s = bvars(*self, names);
        const InstancePtr heart = bfirst(1587, self);
        if (!s || !heart || !blook(cv) || !bplain({cv.hspeed, cv.vspeed, cv.speed, cv.direction, cv.friction}))
            return false;
        const auto &at = heart->ensure_cached_vars();
        if (!bplain({at.x, at.y}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), to_x = bv(at.x) + 8, to_y = bv(at.y) + 8;
        double h = bv(cv.hspeed), v = bv(cv.vspeed), frame = bv(cv.image_index), alpha = bv(cv.image_alpha);
        if (bcmp(h, 0, 6))
            h -= 0.10000000000000001;
        if (bcmp(h, 0, 1))
            h += 0.10000000000000001;
        if (bcmp(to_x, x, 6))
            h += 0.10000000000000001;
        if (bcmp(to_y, y, 6))
            v += 0.10000000000000001;
        if (bcmp(to_y, y, 1))
            v -= 0.12;
        if (bcmp(to_x, x, 1))
            h -= 0.10000000000000001;
        if (bcmp(y, 380, 6))
            h *= 1.1200000000000001;
        if (h == 0 && v == 0)
            return false; // the direction is that of the step before
        const bool again = bcmp(frame, 9, 6) && bcmp(bv(s[1]), 2, 1);
        if (again)
            frame = 5;
        const bool fading = bcmp(frame, 18, 6);
        if (bcmp(frame, 40, 6) || bcmp(frame, 40, 3))
            return false;
        *cv.image_angle = *cv.direction;
        motion_written(*self);
        *cv.friction = 0.29999999999999999;
        *cv.hspeed = h;
        *cv.vspeed = v;
        bvelocity(cv);
        *cv.image_xscale = *s[0];
        *cv.image_yscale = *s[0];
        if (again) {
            *cv.image_index = std::int32_t{5};
            native_add_int(*s[1], 1);
        }
        native_geometry_write(*self);
        if (fading) {
            alpha = (bcmp(alpha, 0.80000000000000004, 6) ? 0.80000000000000004 : alpha) - 0.050000000000000003;
            *cv.image_blend = static_cast<std::int32_t>(lerp_color(static_cast<unsigned>(bv(cv.image_blend)), 16776960U, 0.10000000000000001));
            *cv.image_alpha = alpha;
            if (bcmp(alpha, 0.10000000000000001, 2))
                bdestroy(self);
        }
        return true;
    }
    // The forks that grow as they fly.
    [[gnu::noinline]] bool battle_floweyfork(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("size", "hspeed", "image_xscale", "image_yscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 1> names{"size"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.hspeed, cv.image_xscale, cv.image_yscale}))
            return false;
        if (bcmp(bv(s[0]), 1, 1))
            *s[0] = bv(s[0]) + 0.025000000000000001;
        const double size = bv(s[0]), h = bv(cv.hspeed);
        const double across = bcmp(h, 0, 1) ? -size : bcmp(h, 0, 6) ? size : bv(cv.image_xscale);
        if (across == bv(cv.image_xscale) && size == bv(cv.image_yscale))
            return true;
        *cv.image_xscale = across;
        *cv.image_yscale = size;
        native_geometry_write(*self);
        return true;
    }
    // The teeth of the green soul's turn, whole or in halves.
    [[gnu::noinline]] bool battle_dentata(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("dnty", "siner", "size", "dntyx", "dnty2", "rt", "ssx", "ssy", "halfsies", "maxer", "x", "y",
                                 "image_xscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 10> names{"siner", "size", "halfsies", "maxer", "dnty", "dntyx", "dnty2", "rt", "ssx", "ssy"};
        std::array<Value *, 10> s;
        if (!bfind(*self, names, s) || !bplain({cv.x, cv.y, cv.image_xscale}))
            return false;
        const double t = bv(s[0]), size = bv(s[1]), x = bv(cv.x), y = bv(cv.y);
        const double a = std::sin(t / 4) * 2 * size, b = std::cos(t / 2) * 2 * size, c = std::sin(t / 3) * 4 * size;
        double turn = std::cos(t / 4) * 5;
        const double sx = std::sin(t / 3) * 3 * bv(cv.image_xscale), sy = std::cos(t / 3) * 3;
        const int half = bcmp(bv(s[2]), 0, 3) ? 0 : bcmp(bv(s[2]), 1, 3) ? 1 : bcmp(bv(s[2]), 2, 3) ? 2 : 3;
        Canvas &target = builtin_prologue();
        if (half == 0) {
            bsprite(target, 2290, 0, x + sx, y + a + sy, size, size, turn, 8421504);
            bsprite(target, 2288, 0, x - b + sx, y + c - 4 * size + sy, size, size, turn);
            bsprite(target, 2289, 0, x + b, y - c + 4 * size, size, size, turn);
        } else if (half < 3) {
            turn += half == 1 ? 90 : -90;
            const double away = half == 1 ? x + c - 4 * size : x - c + 4 * size, near = half == 1 ? x - c + 4 * size : x + c - 4 * size;
            bsprite(target, 2284, 0, x + a + sx, y + sy, size, size, turn, 8421504);
            bsprite(target, 2287, 0, away + sx, y - b + sy, size, size, turn);
            bsprite(target, 2286, 0, near + sx, y + b + sy, size, size, turn);
        }
        *s[4] = a;
        *s[5] = b;
        *s[6] = c;
        *s[7] = turn;
        *s[8] = sx;
        *s[9] = sy;
        native_add_int(*s[0], 1);
        if (bcmp(bv(s[3]), 0.80000000000000004, 1))
            *s[3] = bv(s[3]) + 0.10000000000000001;
        *s[1] = bv(s[3]) + std::sin(bv(s[0]) / 2) * 0.02;
        return true;
    }
    // His breath's ball between two walls; a bounce and the way out are the bytecode's.
    [[gnu::noinline]] bool battle_mouthball(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("maxer", "siner", "xprev4", "yprev4", "xprev3", "yprev3", "xprev2", "yprev2", "bounces", "pb", "x", "y",
                                 "xprevious", "yprevious", "hspeed", "vspeed", "image_xscale", "image_yscale"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 10> names{"maxer", "siner", "bounces", "pb", "xprev4", "yprev4", "xprev3", "yprev3", "xprev2", "yprev2"};
        std::array<Value *, 10> s;
        const Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (!bfind(*self, names, s) ||
            !bplain({cv.x, cv.y, cv.xprevious, cv.yprevious, cv.hspeed, cv.vspeed, cv.image_xscale, cv.image_yscale, room_w, room_h}))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), h = bv(cv.hspeed), v = bv(cv.vspeed);
        if (bcmp(x, bv(room_w) + 300, 6) || bcmp(x, -300, 1))
            return false;
        if (bcmp(bv(s[2]), 7, 1) && ((bcmp(x, bv(room_w) - 20, 6) && bcmp(h, 0, 6)) || (bcmp(x, 20, 1) && bcmp(h, 0, 1)) ||
                                     (bcmp(y, bv(room_h) - 20, 6) && bcmp(v, 0, 6)) || (bcmp(y, 20, 1) && bcmp(v, 0, 1))))
            return false;
        if (bcmp(bv(s[0]), 1.1000000000000001, 1))
            *s[0] = bv(s[0]) + 0.10000000000000001;
        const double size = bv(s[0]) + std::sin(bv(s[1]) / 6) * 0.10000000000000001;
        *cv.image_xscale = size;
        *cv.image_yscale = size;
        *s[4] = *s[6];
        *s[5] = *s[7];
        *s[6] = *s[8];
        *s[7] = *s[9];
        *s[8] = *cv.xprevious;
        *s[9] = *cv.yprevious;
        native_add_int(*s[1], 1);
        *s[3] = *s[2];
        native_geometry_write(*self);
        return true;
    }
    // One glove, which the last of a ring shakes.
    [[gnu::noinline]] bool battle_glovepart(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("shakeboy", "shake", "x", "y"))
            return false;
        static constexpr std::array<const char *, 1> names{"shakeboy"};
        Value **const s = bvars(*self, names);
        return s && !bcmp(bv(s[0]), 1, 3);
    }
    // The television on his head showing its faces; noise, shudders and every other show stay in the bytecode.
    [[gnu::noinline]] bool battle_floweytv(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("tvmode", "overnoiser", "shudder", "anim", "animspeed", "animchoice", "animtimer", "size", "siner", "x",
                                 "y", "sprite_index", "image_index"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 9> names{"tvmode", "overnoiser", "shudder", "anim", "animspeed", "animchoice", "animtimer", "size", "siner"};
        std::array<Value *, 9> s;
        if (!bfind(*self, names, s) || !blook(cv) || !bcmp(bv(s[0]), 0, 3) || bcmp(bv(s[1]), 0, 6) || bcmp(bv(s[2]), 0, 6) ||
            bcmp(bv(s[2]), 0, 1) || bv(s[3]) < 0 || bcmp(bv(s[6]) + 1, 100, 6))
            return false;
        const double x = bv(cv.x), y = bv(cv.y), size = bv(s[7]);
        const double ys = size + canonical_double(random) * 0.10000000000000001 + 0.40000000000000002,
                     xs = size + 0.90000000000000002 + canonical_double(random) * 0.10000000000000001;
        const double py = y + 50 + canonical_double(random) * 4, px = x + 20 + canonical_double(random) * 4;
        Canvas &target = builtin_prologue();
        bsprite(target, 2310, bv(s[3]), px, py, xs, ys);
        const double frame = bv(s[3]) + bv(s[4]);
        *s[3] = frame;
        for (const bool turn : {bcmp(frame, bv(s[5]) + 1, 6), bcmp(frame, bv(s[5]) - 1, 1)})
            if (turn)
                *s[4] = -bv(s[4]);
        native_add_int(*s[6], 1);
        bsprite(target, static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), x, y + std::sin(bv(s[8]) / 3), 1, 1, 0, 0xffffff, draw_alpha);
        native_add_int(*s[8], 1);
        return true;
    }
    // Asgore's flames that cross the box from above and below.
    [[gnu::noinline]] bool battle_sidedfire(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("y", "vspeed"))
            return false;
        auto &cv = self->ensure_cached_vars();
        std::array<double, 4> box;
        if (!native_fire_engine_ok() || !bplain({cv.y, cv.vspeed, cv.sprite_index, cv.image_yscale}) || !bborder(box))
            return false;
        const double y = bv(cv.y), v = bv(cv.vspeed);
        if ((bcmp(y, box[3], 6) && bcmp(v, 0, 6)) || (bcmp(y, box[2] - bsprite_height(cv), 1) && bcmp(v, 0, 1)))
            bdestroy(self);
        if (native_touches_heart(self))
            bevent(self, 0);
        return true;
    }
    // draw_self_border(): cut to the battle box.
    [[gnu::noinline]] bool battle_sidedfire_draw(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("l", "t", "w", "h", "ll", "tt", "ww", "hh", "offx", "offy"))
            return false;
        auto &cv = self->ensure_cached_vars();
        std::array<double, 4> box;
        const InstancePtr left = bfirst(759, self), right = bfirst(761, self);
        if (!blook(cv) || !left || !right || !bborder(box))
            return false;
        const auto &lv = left->ensure_cached_vars(), &rv = right->ensure_cached_vars();
        if (!bplain({lv.x, rv.x}))
            return false;
        box[0] = bv(lv.x);
        box[1] = bv(rv.x);
        bool fresh = false;
        const BCut c = bcut(self, cv, box, -1, &fresh);
        if (fresh) {
            self->vars["offx"] = std::int32_t{0};
            self->vars["offy"] = std::int32_t{0};
        }
        if (c.shown)
            assets.draw_sprite_part(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), c.l, c.t, c.w - c.l,
                                    c.h - c.t, bv(cv.x) + c.l, bv(cv.y) + c.t, 1, 1, 0xffffff, draw_alpha);
        return true;
    }
    // The purple glow behind Asgore, but for its end.
    [[gnu::noinline]] bool battle_purpleglow(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("ac", "siner", "i", "amt", "fade"))
            return false;
        static constexpr std::array<const char *, 5> names{"ac", "siner", "i", "amt", "fade"};
        std::array<Value *, 5> s;
        const Value *const room_w = engine_ref(battle_refs[2], "room_width"), *const room_h = engine_ref(battle_refs[3], "room_height");
        if (native_ossafe_code < 0 || !bfind(*self, names, s) || bcmp(bv(s[4]), 1, 3) || !bplain({room_w, room_h}))
            return false;
        const double ac = 1.5 + std::sin(bv(s[1]) / 20), amount = bv(s[3]), w = bv(room_w) + 10, h = bv(room_h);
        *s[0] = ac;
        native_add_int(*s[1], 1);
        for (int i = 0; i < 10; ++i) {
            balpha((0.80000000000000004 - i / 16.0) * amount);
            if (i == 0)
                bcolor(8388736);
            native_ossafe_fill(builtin_prologue(), -10, h - i * i * ac, w, h - (i + 1) * (i + 1) * ac);
        }
        *s[2] = std::int32_t{10};
        balpha(1);
        return true;
    }
    // Asriel's falling stars and the two pictures behind each; the great one is the bytecode's.
    [[gnu::noinline]] bool battle_stormstar(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("xxxxx", "yyyyy", "xxxx", "yyyy", "xxx", "yyy", "xx", "yy", "big", "aa"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 10> names{"xxxxx", "yyyyy", "xxxx", "yyyy", "xxx", "yyy", "xx", "yy", "big", "aa"};
        std::array<Value *, 10> s;
        if (!bfind(*self, names, s) || !blook(cv) || !bplain({cv.xprevious, cv.yprevious}) || bcmp(bv(s[8]), 1, 3))
            return false;
        for (std::size_t k = 0; k < 6; ++k)
            *s[k] = *s[k + 2];
        *s[6] = *cv.xprevious;
        *s[7] = *cv.yprevious;
        const int sprite = static_cast<int>(bv(cv.sprite_index));
        const double xs = bv(cv.image_xscale), ys = bv(cv.image_yscale), angle = bv(cv.image_angle), alpha = bv(cv.image_alpha);
        const auto blend = static_cast<unsigned>(bv(cv.image_blend));
        Canvas &target = builtin_prologue();
        bsprite(target, sprite, 1, bv(s[0]), bv(s[1]), xs, ys, angle, blend, alpha - 0.65000000000000002);
        bsprite(target, sprite, 1, bv(s[4]), bv(s[5]), xs, ys, angle, blend, alpha - 0.5);
        bsprite(target, sprite, bv(cv.image_index), bv(cv.x), bv(cv.y), xs, ys, angle, blend, alpha);
        if (bcmp(bv(s[9]), 0, 6)) {
            *cv.image_angle = angle + bv(s[9]);
            native_geometry_write(*self);
        }
        return true;
    }
    // The small stars one bursts into.
    [[gnu::noinline]] bool battle_regstar(const InstancePtr &self) {
        if (REGML_ENGINE_HAS_ANY("aa", "h_mode", "image_angle", "direction"))
            return false;
        auto &cv = self->ensure_cached_vars();
        static constexpr std::array<const char *, 2> names{"aa", "h_mode"};
        Value **const s = bvars(*self, names);
        if (!s || !bplain({cv.image_angle, cv.direction, cv.speed}))
            return false;
        *cv.image_angle = bv(cv.image_angle) + bv(s[0]);
        if (bcmp(bv(s[1]), 1, 3)) {
            *cv.direction = bv(cv.direction) + 1.5;
            motion_written(*self);
            bturn(cv);
        }
        native_geometry_write(*self);
        return true;
    }
    [[gnu::noinline]] bool battle_venusdraw(const InstancePtr &self) {
        auto &cv = self->ensure_cached_vars();
        if (REGML_ENGINE_HAS_ANY("sprite_index", "image_index", "x", "y", "image_xscale", "image_yscale", "image_alpha") || !blook(cv) ||
            !bplain({cv.image_xscale, cv.image_yscale, cv.image_alpha}))
            return false;
        bsprite(builtin_prologue(), static_cast<int>(bv(cv.sprite_index)), bv(cv.image_index), bv(cv.x), bv(cv.y),
                bv(cv.image_xscale), bv(cv.image_yscale), 0, 0xffffff, bv(cv.image_alpha));
        return true;
    }

    using BattleNative = bool (Impl::*)(const InstancePtr &);
    using BattleScript = bool (Impl::*)(const InstancePtr &, std::span<const Value>);
    int battle_bordercross_code = -1, battle_bonecut_code = -1, battle_monstersum_code = -1;
    std::vector<std::uint8_t> battle_index; // per code: 1 + its place in the table below
    std::array<BattleNative, 128> battle_events{};
    std::array<std::pair<int, BattleScript>, 12> battle_scripts{};
    std::size_t battle_script_count = 0;
    void detect_battle_natives() {
        struct Entry {
            const char *code;
            std::uint64_t hash;
            const char *label;
            BattleNative run;
        };
        static constexpr Entry entries[] = {
            {"gml_Object_obj_vaporized_new_Draw_0", 0xd82e26f7bc4036eeULL, "b_vaporized", &Impl::battle_vaporized},
            {"gml_Object_obj_vaporized_Alarm_0", 0x74532645023fc7c4ULL, "b_vaporized_alarm", &Impl::battle_vaporized_alarm},
            {"gml_Object_obj_iceteeth_Draw_0", 0xd503694553afd67bULL, "b_iceteeth", &Impl::battle_iceteeth},
            {"gml_Object_obj_roundedge_Draw_0", 0x41fe72bb974c7c71ULL, "b_roundedge", &Impl::battle_roundedge},
            {"gml_Object_obj_glydeshot_Draw_0", 0xfe4afc7671a6a1bcULL, "b_glydeshot", &Impl::battle_glydeshot},
            {"gml_Object_obj_ultimatrail_Draw_0", 0x0eb6e11c4e8141fbULL, "b_ultimatrail", &Impl::battle_ultimatrail},
            {"gml_Object_obj_ultimabullet_Step_0", 0xd8bb73c3d3c91555ULL, "b_ultimastep", &Impl::battle_ultimabullet_step},
            {"gml_Object_obj_ultimabullet_Step_2", 0x0f92ccb7ac0a4650ULL, "b_ultimaend", &Impl::battle_ultimabullet_end},
            {"gml_Object_obj_moldessa_body_Draw_0", 0xaa4077222d143742ULL, "b_moldessa", &Impl::battle_moldessa},
            {"gml_Object_obj_barabody_Draw_0", 0x1e7e91e0003b62cfULL, "b_barabody", &Impl::battle_barabody},
            {"gml_Object_obj_parsnik_body_Draw_0", 0x9c3f8c033022010bULL, "b_parsnik", &Impl::battle_parsnik},
            {"gml_Object_obj_astigmatism_body_Draw_0", 0x3d8edaf7bf909183ULL, "b_astigmatism", &Impl::battle_astigmatism},
            {"gml_Object_obj_pyropebody_Draw_0", 0x4d3bf450ac462dcaULL, "b_pyrope", &Impl::battle_pyrope},
            {"gml_Object_obj_afterimage_asriel_Draw_0", 0x376f279aa7127185ULL, "b_afterimage", &Impl::battle_afterimage},
            {"gml_Object_blt_clawbullet_white_Draw_0", 0xf840dfcece114a9aULL, "b_clawbullet", &Impl::battle_clawbullet},
            {"gml_Object_obj_butterflybullet_Step_0", 0xa558476b925da1dbULL, "b_butterfly", &Impl::battle_butterfly},
            {"gml_Object_obj_handlightning_Step_0", 0x9dae1f2c41c2de0aULL, "b_handlightning", &Impl::battle_handlightning},
            {"gml_Object_obj_amalgambul_parent_Step_2", 0xd62b7cc99ea7c872ULL, "b_amalgam", &Impl::battle_amalgam_end},
            {"gml_Object_obj_genericfire_Step_0", 0xbea77bb73118162fULL, "b_genericfire", &Impl::battle_genericfire},
            {"gml_Object_blt_parent_Step_2", 0x017b06417e6364a0ULL, "b_turnend", &Impl::battle_turn_end},
            {"gml_Object_blt_dummybullet_Draw_0", 0x2219a553584d1a09ULL, "b_selfborder", &Impl::battle_border_self},
            {"gml_Object_obj_lborder_Step_2", 0xd551144c1012f32eULL, "b_side_left", &Impl::battle_side<BSide::left>},
            {"gml_Object_obj_rborder_Step_2", 0x76d944c8e694e89bULL, "b_side_right", &Impl::battle_side<BSide::right>},
            {"gml_Object_obj_uborder_Step_0", 0x41dabb023d35c11aULL, "b_side_up", &Impl::battle_side<BSide::up>},
            {"gml_Object_obj_dborder_Step_0", 0x23e58ec0db22cb03ULL, "b_side_down", &Impl::battle_side<BSide::down>},
            {"gml_Object_obj_time_Draw_76", 0x907933042a5ab566ULL, "b_window", &Impl::battle_window_scale},
            {"gml_Object_obj_maddum_drawer_Draw_0", 0xe4f888c89bf6a7d9ULL, "b_maddummy", &Impl::battle_maddummy},
            {"gml_Object_blt_dummybullet_Step_0", 0x2b10dcb7a2226c2eULL, "b_dummybullet", &Impl::battle_dummybullet},
            {"gml_Object_obj_astigmatism_bullet_Step_0", 0x4af0669b6462cdc1ULL, "b_astigbullet", &Impl::battle_astigbullet},
            {"gml_Object_obj_blockbullet_Draw_0", 0x36da8a554c476494ULL, "b_blockbullet", &Impl::battle_blockbullet},
            {"gml_Object_obj_strangetangle_Alarm_0", 0xe55d20a4affcb7c1ULL, "b_tangle", &Impl::battle_tangle_alarm},
            {"gml_Object_obj_insanesq_Draw_0", 0xc229efb0191dc973ULL, "b_insanesq", &Impl::battle_insanesq},
            {"gml_Object_obj_shockermaker_Draw_0", 0xab4c012ca842dc24ULL, "b_shocker", &Impl::battle_shocker},
            {"gml_Object_blt_topbone_Draw_0", 0x90d2e504bc969f39ULL, "b_topbone", &Impl::battle_topbone},
            {"gml_Object_blt_sizebone_Draw_0", 0xf583700f557bfd18ULL, "b_sizebone", &Impl::battle_sizebone},
            {"gml_Object_obj_sans_bonebul_Draw_0", 0x95e45a4c9cdfcd13ULL, "b_bonebul", &Impl::battle_bonebul},
            {"gml_Object_obj_sunbullet_Step_0", 0x015efe0460bb14ffULL, "b_sunbullet", &Impl::battle_sunbullet},
            {"gml_Object_obj_time_Step_1", 0x268763ad49fb03b8ULL, "b_time", &Impl::battle_time},
            {"gml_Object_obj_gasterblaster_Draw_0", 0x5e2b872cf50255f2ULL, "b_blaster", &Impl::battle_blaster},
            {"gml_Object_obj_asgoreb_body_Draw_0", 0x054eb3a8af8d0d2fULL, "b_asgore", &Impl::battle_asgore},
            {"gml_Object_obj_asgorespear_Draw_0", 0x55fb93331e2f3071ULL, "b_asgorespear", &Impl::battle_asgorespear},
            {"gml_Object_obj_migospel_body_Draw_0", 0x6b06f0988e0ec9c3ULL, "b_migospel", &Impl::battle_migospel},
            {"gml_Object_obj_whimsalot_body_Draw_0", 0x1b1843566df205b7ULL, "b_whimsalot", &Impl::battle_whimsalot},
            {"gml_Object_obj_wizardbody_Draw_0", 0xd202e7daba29d594ULL, "b_wizard", &Impl::battle_wizard},
            {"gml_Object_obj_finalknight_body_Draw_0", 0x93a9e2a81bea85d2ULL, "b_finalknight", &Impl::battle_finalknight},
            {"gml_Object_obj_kissybullet_pl_Step_0", 0x008694f84518bfb9ULL, "b_kissy", &Impl::battle_kissy},
            {"gml_Object_obj_mettfodder_Step_0", 0x45ff80d582bba36fULL, "b_mettfodder", &Impl::battle_mettfodder},
            {"gml_Object_obj_plusbomb_Step_0", 0xf33a059336941854ULL, "b_plusbomb", &Impl::battle_plusbomb},
            {"gml_Object_obj_mettb_body_Draw_0", 0x4799c2b91096cc79ULL, "b_mettex", &Impl::battle_mettex},
            {"gml_Object_obj_speartile_Step_0", 0x2b06da07fb7709cfULL, "b_speartile", &Impl::battle_speartile},
            {"gml_Object_obj_spearblocker_Draw_0", 0xaabd17e04b02826bULL, "b_spearblocker", &Impl::battle_spearblocker},
            {"gml_Object_obj_undynex_body_Draw_0", 0x8516ba8f5c9dbfa2ULL, "b_undynex", &Impl::battle_undynex},
            {"gml_Object_obj_afinal_body_Draw_0", 0x2c65fef6e993b980ULL, "b_afinal", &Impl::battle_afinal},
            {"gml_Object_blt_roachbullet_Step_2", 0xcd01c2a0f58c4ec6ULL, "b_roachbullet", &Impl::battle_roachbullet},
            {"gml_Object_blt_splinter_Step_0", 0x0b42fec195445656ULL, "b_splinter", &Impl::battle_splinter},
            {"gml_Object_obj_base_writer_Step_1", 0x899f80d3bea6be44ULL, "b_writerstep", &Impl::battle_writer_step},
            {"gml_Object_obj_base_writer_Alarm_0", 0x53ea0851ed253799ULL, "b_writeralarm", &Impl::battle_writer_alarm},
            {"gml_Object_obj_floweypipetest_Draw_0", 0x79c25d695be8780cULL, "b_pipes1", &Impl::battle_flowey_pipes<1>},
            {"gml_Object_obj_floweypipetest_2_Draw_0", 0x9975acc6e43999f3ULL, "b_pipes2", &Impl::battle_flowey_pipes<2>},
            {"gml_Object_obj_floweypipetest_3_Draw_0", 0xaecf4098089c1c42ULL, "b_pipes3", &Impl::battle_flowey_pipes<3>},
            {"gml_Object_obj_sidestalk_Draw_0", 0xd2ca0e0232aa9a3eULL, "b_fstalk", &Impl::battle_flowey_stalk},
            {"gml_Object_obj_bgpipe_Draw_0", 0xbfc73a146e39f99fULL, "b_fbgpipe", &Impl::battle_flowey_bgpipe},
            {"gml_Object_obj_vines_flowey_Draw_0", 0xcf1a607a45ded150ULL, "b_fvines", &Impl::battle_flowey_vines},
            {"gml_Object_obj_floweyarm_Draw_0", 0x49b7e6a0bcaa2da8ULL, "b_farm", &Impl::battle_flowey_arm},
            {"gml_Object_obj_fleshface_Draw_0", 0x886b82fd815465fcULL, "b_fflesh", &Impl::battle_flowey_flesh},
            {"gml_Object_obj_floweyx_flipeye_Draw_0", 0x14622ef535025b28ULL, "b_fflipeye", &Impl::battle_flowey_flipeye},
            {"gml_Object_obj_floweyx_lefteye_Draw_0", 0x3124a3ea674b48baULL, "b_flefteye", &Impl::battle_flowey_lefteye},
            {"gml_Object_obj_floweyx_mouth_Draw_0", 0x746061ffac44f2a5ULL, "b_fmouth", &Impl::battle_flowey_mouth},
            {"gml_Object_obj_flowey_bgdraw_Draw_0", 0x611cd95504f7eec6ULL, "b_fback", &Impl::battle_flowey_back},
            {"gml_Object_obj_gigavine_preview_Draw_0", 0x5a3706dc24803d55ULL, "b_fvinemark", &Impl::battle_flowey_vinemark},
            {"gml_Object_obj_6knife_Step_0", 0x58a692cbde126bd3ULL, "b_sixknife", &Impl::battle_sixknife},
            {"gml_Object_obj_gigavine_Step_0", 0x23f99400926cafa6ULL, "b_gigavine", &Impl::battle_gigavine},
            {"gml_Object_obj_floweyfly_Step_0", 0x0b309e3700b6efd7ULL, "b_floweyfly", &Impl::battle_floweyfly},
            {"gml_Object_obj_mouthball_s_Step_0", 0x7e09be59c9f1e9bdULL, "b_mouthtrail", &Impl::battle_mouthtrail},
            {"gml_Object_obj_6shoe_master_Draw_0", 0xd159777cfe227710ULL, "b_sixshoe", &Impl::battle_sixshoe},
            {"gml_Object_obj_venus_pl_Draw_0", 0x16a1be33e014a0ebULL, "b_venusdraw", &Impl::battle_venusdraw},
            {"gml_Object_obj_floweyx_flame_Step_0", 0x9782e4ad7f747b02ULL, "b_floweyflame", &Impl::battle_floweyflame},
            {"gml_Object_obj_f_handfork_Step_0", 0x875f149f52aad664ULL, "b_floweyfork", &Impl::battle_floweyfork},
            {"gml_Object_obj_dentata_full_Draw_0", 0x6c8605e0c1463dbfULL, "b_dentata", &Impl::battle_dentata},
            {"gml_Object_obj_mouthball_Step_0", 0x21022545e04da96aULL, "b_mouthball", &Impl::battle_mouthball},
            {"gml_Object_obj_6glove_part_Step_0", 0xb8b24182cc3468b7ULL, "b_glovepart", &Impl::battle_glovepart},
            {"gml_Object_obj_floweyx_tv_Draw_0", 0xedd9c7da0150dc4aULL, "b_floweytv", &Impl::battle_floweytv},
            {"gml_Object_obj_sided_fire_Step_0", 0xea41909ecf2c8ffaULL, "b_sidedfire", &Impl::battle_sidedfire},
            {"gml_Object_obj_sided_fire_Draw_0", 0x8d23123dec80f181ULL, "b_sidedfire_draw", &Impl::battle_sidedfire_draw},
            {"gml_Object_obj_purplegradienter_Draw_0", 0x9cbb17825f6d2ca5ULL, "b_purpleglow", &Impl::battle_purpleglow},
            {"gml_Object_obj_stormstar_Draw_0", 0x7b5daf56209e4bbcULL, "b_stormstar", &Impl::battle_stormstar},
            {"gml_Object_obj_regstar_blt_Step_0", 0x205c50b157fccd8aULL, "b_regstar", &Impl::battle_regstar},
            {"gml_Object_obj_6glove_boss_Step_0", 0x79c558d41538b070ULL, "b_sixglove", &Impl::battle_sixglove},
            {"gml_Object_obj_eyeshot_a_Step_0", 0x44886e3b42ac0dd7ULL, "b_eyeshot", &Impl::battle_eyeshot},
            {"gml_Object_obj_spinbullet_huge_Step_0", 0x1369b6d6da30f52bULL, "b_spinbullet", &Impl::battle_spinbullet},
            {"gml_Object_obj_bouncersteam_Create_0", 0x2e21d1d325d0a60cULL, "r_steam", &Impl::room_steam_create},
            {"gml_Object_obj_bounceright_Step_0", 0x742f58230f896332ULL, "r_spring", &Impl::room_spring_step},
            {"gml_Object_obj_bounceright_Alarm_1", 0x0e9149e929b9a88bULL, "r_springpuff", &Impl::room_spring_alarm},
            {"gml_Object_obj_hotland_rededge_x_Draw_0", 0xa8a9fa80e1a9da7dULL, "r_rededge_x", &Impl::room_rededge_draw<true>},
            {"gml_Object_obj_bluelaser_o_Draw_0", 0x0f03f9b64530f95dULL, "r_laser", &Impl::room_laser_draw},
            {"gml_Object_obj_core_lightstrip_m_Draw_0", 0xf6e81b922fa41a06ULL, "r_light_m", &Impl::room_lightstrip_draw<true>},
            {"gml_Object_obj_core_lightstrip_Draw_0", 0x2684f9c4d264c50cULL, "r_light", &Impl::room_lightstrip_draw<false>},
            {"gml_Object_obj_tileguytileparent_Step_2", 0xd3bb5eac0a97a20cULL, "r_tile", &Impl::room_puzzletile_end},
            {"gml_Object_obj_tileblue_Step_0", 0xb8fdce84949df6c1ULL, "r_watertile", &Impl::room_watertile_step},
            {"gml_Object_obj_insidiousconveyor_Draw_0", 0x3c54cf875a07aeafULL, "r_belt", &Impl::room_belt_draw},
            {"gml_Object_obj_redpipev_Draw_0", 0x4db491722b0b39a8ULL, "r_redpipe", &Impl::room_redpipe_draw},
            {"gml_Object_obj_piper_bluejet_Draw_0", 0x0b19b53c0a153ff6ULL, "r_bluejet", &Impl::room_bluejet_draw},
            {"gml_Object_obj_handlightning_Create_0", 0xc5c877be21e038d5ULL, "r_spark", &Impl::room_handlightning_create},
            {"gml_Object_obj_handlightning_Alarm_0", 0xad74a3f7e10f0db1ULL, "r_spark_on", &Impl::room_handlightning_alarm},
            {"gml_Object_obj_stormstar_Step_0", 0xbd4dd7b977c56d05ULL, "r_star", &Impl::room_stormstar_step},
            {"gml_Object_obj_orangeparticle_Create_0", 0x158efecd43ebacedULL, "r_ember", &Impl::room_orangeparticle_create},
            {"gml_Object_obj_asriel_body_Draw_0", 0x82952742f7c6bd58ULL, "r_asriel", &Impl::room_asriel_draw},
            {"gml_Object_obj_finalbarrier_Draw_0", 0xaf172dc34e476a64ULL, "r_barrier", &Impl::room_barrier_draw},
        };
        static_assert(std::size(entries) <= std::tuple_size_v<decltype(battle_events)>);
        battle_index.assign(package.code().size(), 0);
        for (std::size_t k = 0; k < std::size(entries); ++k) {
            const int code = detect_native_script(entries[k].code, entries[k].hash, entries[k].label);
            battle_events[k] = entries[k].run;
            if (code >= 0 && static_cast<std::size_t>(code) < battle_index.size())
                battle_index[static_cast<std::size_t>(code)] = static_cast<std::uint8_t>(k + 1);
        }
        // The Draw of some twenty more bullets is the same line.
        if (const auto first = code_ids.find("gml_Object_blt_dummybullet_Draw_0");
            first != code_ids.end() && battle_index[static_cast<std::size_t>(first->second)]) {
            const auto &codes = package.code();
            const auto same = static_cast<std::size_t>(first->second);
            const auto hash = native_canonical_hash(same);
            for (std::size_t k = 0; k < codes.size(); ++k)
                if (!battle_index[k] && codes[k].bytecode_length == codes[same].bytecode_length &&
                    package.code_name(k).ends_with("_Draw_0") && native_canonical_hash(k) == hash)
                    battle_index[k] = battle_index[same];
        }
        battle_bonecut_code = detect_native_script("gml_Object_obj_sans_bonebul_Other_20", 0x241497cac5c370a5ULL, "b_bonecut");
        battle_monstersum_code = detect_native_script("gml_Script_scr_monstersum", 0xc636cdfc8fe48736ULL, "b_monstersum");
        battle_bordercross_code = detect_native_script("gml_Script_scr_bordercross", 0x91c9db83e0f9fc42ULL, "b_bordercross");
        room_colorcycle_code = detect_native_script("gml_Script_scr_colorcycle", 0xa6c51416aeacb3f1ULL, "r_colorcycle");
        battle_script_count = 0;
        const auto script = [&](int code, BattleScript run) {
            if (code >= 0)
                battle_scripts[battle_script_count++] = {code, run};
        };
        battle_name_code = detect_native_script("gml_Script_scr_draw_name_curs", 0x0f0d0b6394f78d9fULL, "b_name");
        battle_strlen_code = detect_native_script("gml_Script_strlen", 0x847e655259979142ULL, "b_strlen");
        battle_control_code = detect_native_script("gml_Script_control_update", 0xd3d8ccb587a03670ULL, "b_control");
        battle_check_code = detect_native_script("gml_Script_control_check", 0x9925e4f2db72cb3bULL, "b_check");
        battle_pressed_code = detect_native_script("gml_Script_control_check_pressed", 0xca09013207f26bf8ULL, "b_pressed");
        script(battle_bordercross_code, &Impl::battle_bordercross);
        script(detect_native_script("gml_Script_scr_drawtext_centered_scaled", 0x9d895d24d3ac0875ULL, "b_centered"), &Impl::battle_centered_text);
        battle_newline_code = detect_native_script("gml_Script_SCR_NEWLINE", 0x46271595f76a97afULL, "b_newline");
        script(battle_newline_code, &Impl::battle_newline);
        const int info = detect_native_script("gml_Script_scr_binfowrite", 0xf26eacf6899c2a82ULL, "b_info");
        const bool battle_info_known = info >= 0 && battle_name_code >= 0;
        battle_info_patched = false;
        script(info, &Impl::battle_info);
        if (const int patched = detect_native_script("gml_Script_scr_binfowrite", 0x18546bbefb2722b5ULL, "b_info_es"),
            name = detect_native_script("gml_Script_scr_draw_name_curs", 0x472e5669e61cd5b4ULL, "b_name_es");
            patched >= 0 && name >= 0 && !battle_info_known) {
            battle_info_patched = true;
            battle_name_code = name;
            script(patched, &Impl::battle_info);
        }
        script(detect_native_script("gml_Script_SCR_BORDERSETUP", 0x75b36a3a75504957ULL, "b_bordersetup"), &Impl::battle_bordersetup);
        script(detect_native_script("gml_Script_scr_waver_height", 0x1afe5293bdf9f9e3ULL, "b_waverheight"), &Impl::battle_waver_height);
        script(detect_native_script("gml_Script_scr_fx_waver_scanline", 0x7d4160125ff4c223ULL, "b_waverscan"), &Impl::battle_waver_scanline);
        script(detect_native_script("gml_Script_draw_self_border", 0x5d790445b7fd7cdaULL, "b_border"), &Impl::battle_border_script);
        script(detect_native_script("gml_Script_draw_self_border_ext", 0xd088a056e0bdb193ULL, "b_borderext"), &Impl::battle_border_ext);
    }
