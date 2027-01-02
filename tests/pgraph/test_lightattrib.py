from panda3d import core

# Some dummy lights we can use for our light attributes.
spot = core.NodePath(core.Spotlight("spot"))
point = core.NodePath(core.PointLight("point"))
ambient = core.NodePath(core.AmbientLight("ambient"))

def make_lit_scene(*light_names):
    root = core.NodePath("root")
    model = root.attach_new_node("model")
    for name in light_names:
        model.set_light(root.attach_new_node(core.PointLight(name)))
    return root


def bam_roundtrip(root):
    return core.NodePath.decode_from_bam_stream(root.encode_to_bam_stream())


def test_lightattrib_compose_add():
    # Tests a case in which a child node adds another light.
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(spot)

    lattr2 = core.LightAttrib.make()
    lattr2 = lattr2.add_on_light(point)

    lattr3 = lattr1.compose(lattr2)
    assert lattr3.get_num_on_lights() == 2

    assert spot in lattr3.on_lights
    assert point in lattr3.on_lights


def test_lightattrib_compose_subtract():
    # Tests a case in which a child node disables a light.
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(spot)
    lattr1 = lattr1.add_on_light(point)

    lattr2 = core.LightAttrib.make()
    lattr2 = lattr2.add_off_light(ambient)
    lattr2 = lattr2.add_off_light(point)

    lattr3 = lattr1.compose(lattr2)
    assert lattr3.get_num_on_lights() == 1

    assert spot in lattr3.on_lights
    assert point not in lattr3.on_lights
    assert ambient not in lattr3.on_lights


def test_lightattrib_compose_both():
    # Tests a case in which a child node both enables and disables a light.
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(spot)
    lattr1 = lattr1.add_on_light(point)

    lattr2 = core.LightAttrib.make()
    lattr2 = lattr2.add_on_light(ambient)
    lattr2 = lattr2.add_on_light(spot)
    lattr2 = lattr2.add_off_light(point)

    lattr3 = lattr1.compose(lattr2)
    assert lattr3.get_num_on_lights() == 2

    assert spot in lattr3.on_lights
    assert point not in lattr3.on_lights
    assert ambient in lattr3.on_lights


def test_lightattrib_compose_alloff():
    # Tests a case in which a child node disables all lights.
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(spot)
    lattr1 = lattr1.add_on_light(point)
    assert lattr1.get_num_on_lights() == 2

    lattr2 = core.LightAttrib.make_all_off()
    assert lattr2.has_all_off()

    lattr3 = lattr1.compose(lattr2)
    assert lattr3.get_num_on_lights() == 0
    assert lattr3.get_num_off_lights() == 0
    assert lattr3.has_all_off()


def test_lightattrib_compare():
    lattr1 = core.LightAttrib.make()
    lattr2 = core.LightAttrib.make()
    assert lattr1.compare_to(lattr2) == 0

    # All-off should not compare equal to empty
    lattr2 = core.LightAttrib.make_all_off()
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # If both have the same light, they are equal
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(spot)
    lattr2 = core.LightAttrib.make()
    lattr2 = lattr2.add_on_light(spot)
    assert lattr1.compare_to(lattr2) == 0
    assert lattr2.compare_to(lattr1) == 0

    # Adding an extra light makes it unequal
    lattr2 = lattr2.add_on_light(point)
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # Different lights altogether is of course unequal
    lattr1 = core.LightAttrib.make()
    lattr1 = lattr1.add_on_light(point)
    lattr2 = core.LightAttrib.make()
    lattr2 = lattr2.add_on_light(spot)
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # An on light is not the same as an off light
    lattr1 = core.LightAttrib.make().add_on_light(spot)
    lattr2 = core.LightAttrib.make().add_off_light(spot)
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # If both have the same off light, they are equal
    lattr1 = core.LightAttrib.make().add_off_light(spot)
    lattr2 = core.LightAttrib.make().add_off_light(spot)
    assert lattr1.compare_to(lattr2) == 0
    assert lattr2.compare_to(lattr1) == 0

    # Off light should not be equal to empty
    lattr1 = core.LightAttrib.make().add_off_light(spot)
    lattr2 = core.LightAttrib.make_all_off()
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # Off light should not be equal to all-off
    lattr1 = core.LightAttrib.make().add_off_light(spot)
    lattr2 = core.LightAttrib.make_all_off()
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)

    # Different off lights shouldn't be equal either, of course
    lattr1 = core.LightAttrib.make().add_off_light(spot)
    lattr2 = core.LightAttrib.make().add_off_light(point)
    assert lattr1.compare_to(lattr2) != 0
    assert lattr2.compare_to(lattr1) != 0
    assert lattr2.compare_to(lattr1) == -lattr1.compare_to(lattr2)


def test_lightattrib_bam_cache_valid():
    bam_roundtrip(make_lit_scene(*"abcdefgh"))
    assert core.RenderAttrib.validate_attribs()


def test_lightattrib_bam_unique():
    root = bam_roundtrip(make_lit_scene(*"abcdefgh"))
    loaded = root.find("model").get_attrib(core.LightAttrib)

    made = core.LightAttrib.make()
    for light in reversed(root.find_all_matches("+PointLight")):
        made = made.add_on_light(light)

    assert made.this == loaded.this


def test_lightattrib_bam_refcount():
    root = make_lit_scene("light")
    original = root.find("model").get_attrib(core.LightAttrib)
    loaded = bam_roundtrip(root).find("model").get_attrib(core.LightAttrib)
    assert loaded.get_ref_count() == original.get_ref_count()


def test_lightattrib_bam_registry():
    light = core.NodePath(core.PointLight("registered"))
    registry = core.AttribNodeRegistry.get_global_ptr()
    registry.add_node(light)
    try:
        root = bam_roundtrip(make_lit_scene("registered"))
    finally:
        registry.remove_node(registry.find_node(light))

    loaded = root.find("model").get_attrib(core.LightAttrib)
    made = core.LightAttrib.make().add_on_light(light)
    assert loaded.get_on_light(0) == light
    assert made.this == loaded.this


def test_lightattrib_bam_registry_off_reload():
    # Loading the same bam several times, with an off light that's in the
    # AttribNodeRegistry, should yield the same LightAttrib every time.
    light = core.NodePath(core.DirectionalLight("registered_off"))
    registry = core.AttribNodeRegistry.get_global_ptr()
    registry.add_node(light)
    try:
        root = core.NodePath("root")
        root.attach_new_node("model").set_light_off(light)
        data = root.encode_to_bam_stream()

        loaded = [core.NodePath.decode_from_bam_stream(data) for i in range(10)]
    finally:
        registry.remove_node(registry.find_node(light))

    attribs = [np.find("model").get_attrib(core.LightAttrib) for np in loaded]
    made = core.LightAttrib.make().add_off_light(light)
    for attrib in attribs:
        assert attrib.get_off_light(0) == light
        assert attrib.this == made.this

    del attribs, made, loaded
    core.RenderState.garbage_collect()
    core.RenderAttrib.garbage_collect()
    assert core.RenderAttrib.validate_attribs()
    assert core.RenderState.validate_states()
