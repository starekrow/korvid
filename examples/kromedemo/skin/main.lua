-- The skin's handlers (main.kim names this file): its model, and what a press of its buttons does.
return {
  model = { title = "A skin from a directory", pressed = "", dial = 0.5, turn = 40, along = 60 },
  on = {
    skin = function(id) model.pressed = id end,
  },
}
