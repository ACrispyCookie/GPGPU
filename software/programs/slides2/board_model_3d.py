"""The 3D board that the slides draw: the Smart Zynq SL of riscv-gpgpu.github.io, as boxes.

Coordinates are millimetres in the site's model (src/landing.html, boardGroup): x along the long side, y up from
the bottom of the standoffs, z along the short side. generate.py moves the centre of the PCB to the origin.

The top and the bottom of the PCB, and the top of every box, take their colours from two textures that look
straight down and straight up at the site's model (images/board-top.png, images/board-bottom.png): u is x to the
right and v is z down over TEXTURE_RECT, on both. The other faces have one colour each.
"""

TEXTURE_RECT = (-41.6, 46.3, -26.5, 27.5)  # x0, x1, z0, z1 of both textures
TEXTURES = ("images/board-top.png", "images/board-bottom.png")
LEVELS = (4, 3)  # mip levels of each texture, from its full size down by halves

PCB = ((-40.7, 6.0, -26.5), (45.44, 7.6, 27.5))
CENTRE = ((PCB[0][0] + PCB[1][0]) / 2, (PCB[0][1] + PCB[1][1]) / 2, (PCB[0][2] + PCB[1][2]) / 2)

EDGE = "#202124"      # the PCB's edges
METAL = "#b9bec6"     # connector shells
OPENING = "#2a2b2f"   # the open end of a connector
PLASTIC = "#151518"
BRASS = "#cfa452"
CHIP = "#1b1c1f"

# (name, lowest corner, highest corner, side colour, {face: colour} for the faces that differ).
# Faces: -x, +x, -y, +y, -z, +z. The top (+y) of every box comes from the top texture, and the bottom of the PCB
# from the bottom texture.
BOXES = [
    ("pcb", *PCB, EDGE, {}),
    ("ethernet", (-41.5, 7.6, 1.5), (-19.7, 20.9, 17.9), METAL, {"-x": OPENING}),
    ("hdmi", (-41.3, 7.6, -17.6), (-30.2, 13.5, -3.2), METAL, {"-x": OPENING}),
    ("usb", (38.45, 7.6, -17.82), (45.85, 10.8, -8.88), METAL, {"+x": OPENING}),
    ("jtag", (37.0, 7.6, -2.3), (46.2, 16.5, 18.0), PLASTIC, {}),
    ("zynq", (-9.5, 7.6, -9.5), (9.5, 9.4, 9.5), CHIP, {}),
    ("ddr", (11.5, 7.6, -6.3), (19.5, 8.8, 7.7), CHIP, {}),
    *((f"standoff{i}", (x0, 0.0, z0), (x0 + 4.76, 6.0, z0 + 5.5), BRASS, {})
      for i, (x0, z0) in enumerate(((-38.58, -24.75), (38.56, -24.75), (-38.58, 20.25), (38.56, 20.25)))),
    *((f"nut{i}", (x0, 7.6, z0), (x0 + 4.5, 9.0, z0 + 5.2), BRASS, {})
      for i, (x0, z0) in enumerate(((-38.45, -24.6), (38.69, -24.6), (-38.45, 20.4), (38.69, 20.4)))),
]
FACES = ("-x", "+x", "-y", "+y", "-z", "+z")
