"""hello_python: examples/hello in Python, over examples/pykorvid. One sprite, the blob,
in a ktable of its own. The arrow keys steer it (the "move" action, read by the system
steer); Space pulses it: steer emits Pulsed, a handler makes the blob large and orange
and schedules Calm 20 ticks out, and Calm's handler puts it back. Every key that goes
down is logged.

Beside examples/hello_c/src/main.c: the tables are the same tables, said with decorators.
There is no state record and no id looked up, since names are resolved as they are used
and what the game remembers is Python's. Calls with no wrapper of their own (the action
map, the material) are the C functions, as kv.c.<name>, taking what the library's notes on
them allow: a list for a pointer and its count, "axis2" for KV_ACTION_AXIS2, and what C
writes through a pointer as the result.
"""
import sys

import korvid as kv

c = kv.c

SPEED = 360.0        # world units (pixels) a second
SIZE = 128.0         # the blob at rest: the 64-pixel ball, twice
PULSE_SIZE = 192.0   # and pulsing
PULSE_TICKS = 20     # a third of a second at 60 Hz
HALF_W, HALF_H = 480.0, 270.0   # the field: the window's size at the start
REST = (0.35, 0.75, 1.0, 1.0)
PULSE = (1.0, 0.55, 0.15, 1.0)

game = kv.Module("hello_python")

# ---- what happens to the blob, and what it is -------------------------------------------------
Pulsed = game.event("Pulsed", blob=kv.Handle)
Calm = game.event("Calm", blob=kv.Handle)
game.ktable(".blob", "Transform2, Sprite", capacity=1)

actions = {}   # the player's actions by name, looked up in startup


def clamp(v, lo, hi):
    return lo if v < lo else hi if v > hi else v


# ---- systems ---------------------------------------------------------------------------------

@game.system(".steer", phase="sim", reads="input.actions, .blob.@alive", writes=".blob.Transform2", emits="Pulsed")
def steer(ctx):
    """Phase Sim: the blob goes where "move" points, and stays in the field. Space emits Pulsed."""
    held = c.kv_input_ctx_actions(ctx)
    direction = c.kv_action_axis(held, actions["move"])
    transforms = ctx.column(".blob", "Transform2", write=True)
    handles = ctx.handles(".blob")
    for row in ctx.rows(".blob"):
        p = transforms[row].position
        p.x = clamp(p.x + direction.x * SPEED * ctx.dt, -HALF_W, HALF_W)
        p.y = clamp(p.y + direction.y * SPEED * ctx.dt, -HALF_H, HALF_H)
        if c.kv_action_pressed(held, actions["pulse"]):
            ctx.emit(Pulsed(blob=handles[row]))


# ---- handlers --------------------------------------------------------------------------------

def set_look(ctx, blob, tint, size):
    """One blob's look. A handle from a delivered event is live, so its index is a row."""
    look = ctx.column(".blob", "Sprite", write=True)[kv.handle_index(blob)]
    look.tint = tint
    look.size = (size, size)


@game.handler(Pulsed, phase="sim", writes=".blob.Sprite")
def on_pulsed(ctx, pulses):
    """After steer: large and orange now, back to rest in PULSE_TICKS."""
    for e in pulses:
        set_look(ctx, e.blob, PULSE, PULSE_SIZE)
        ctx.schedule_in(Calm(blob=e.blob), PULSE_TICKS)
        kv.log("tick %d: pulse" % ctx.tick, tag="hello_python")


@game.handler(Calm, phase="input", writes=".blob.Sprite")
def on_calm(ctx, calms):
    """At the start of the tick the timer is due."""
    for e in calms:
        set_look(ctx, e.blob, REST, SIZE)
        kv.log("tick %d: calm" % ctx.tick, tag="hello_python")


@game.handler("KeyDown", phase="input")
def on_key(ctx, keys):
    """Every key that went down, as the window delivered it."""
    for k in keys:
        if not k.repeat:
            kv.log("tick %d: key %s" % (ctx.tick, c.kv_key_name(k.key)), tag="hello_python")


@game.handler("ExitRequested", phase="sim")
def on_exit(ctx, exits):
    """The window closed, Escape, or --run-seconds ran out. Nothing to save: quit."""
    why = {c.KV_EXIT_ESCAPE: "Escape", c.KV_EXIT_WINDOW_CLOSED: "window closed"}.get(exits[0].reason, "timer")
    kv.log("tick %d: exit requested (%s)" % (ctx.tick, why), tag="hello_python")
    ctx.engine.quit()


# ---- startup ---------------------------------------------------------------------------------

@game.startup
def startup(engine):
    if not c.kv_input_actions(engine, [
            c.kv_action_desc.make(name="move", kind="axis2", bindings="keys Up Down Left Right, keys W S A D, stick left, dpad"),
            c.kv_action_desc.make(name="pulse", kind="button", bindings="key Space, pad South")]):
        return False
    for name in ("move", "pulse"):
        actions[name] = c.kv_action_find(c.kv_input_actions_get(engine), name)

    ball = c.kv_asset_load_material(engine, "hello_python/ball.material.json")
    at = c.kv_transform2.make(0.0, 0.0)
    look = c.kv_sprite.make(material=c.kv_asset_material(engine, ball), size=(SIZE, SIZE), tint=REST, layer=1)
    blob = engine.spawn("hello_python.blob", at, look)
    kv.log("the blob is up", tag="hello_python")
    return blob != 0


if __name__ == "__main__":
    sys.exit(kv.run(game, title="hello, korvid (Python)", width=960, height=540))
