from panda3d import core


def make_clipped_scene(*plane_names):
    root = core.NodePath("root")
    model = root.attach_new_node("model")
    for i, name in enumerate(plane_names):
        plane = core.PlaneNode(name, core.LPlane(0, 0, 1, -i))
        model.set_clip_plane(root.attach_new_node(plane))
    return root


def bam_roundtrip(root):
    return core.NodePath.decode_from_bam_stream(root.encode_to_bam_stream())


def test_clipplaneattrib_bam_cache_valid():
    bam_roundtrip(make_clipped_scene(*"abcdefgh"))
    assert core.RenderAttrib.validate_attribs()


def test_clipplaneattrib_bam_unique():
    root = bam_roundtrip(make_clipped_scene(*"abcdefgh"))
    loaded = root.find("model").get_attrib(core.ClipPlaneAttrib)

    made = core.ClipPlaneAttrib.make()
    for plane in reversed(root.find_all_matches("+PlaneNode")):
        made = made.add_on_plane(plane)

    assert made.this == loaded.this


def test_clipplaneattrib_bam_refcount():
    root = make_clipped_scene("plane")
    original = root.find("model").get_attrib(core.ClipPlaneAttrib)
    loaded = bam_roundtrip(root).find("model").get_attrib(core.ClipPlaneAttrib)
    assert loaded.get_ref_count() == original.get_ref_count()


def test_clipplaneattrib_bam_registry():
    plane = core.NodePath(core.PlaneNode("registered", core.LPlane(0, 0, 1, 0)))

    registry = core.AttribNodeRegistry.get_global_ptr()
    registry.add_node(plane)
    try:
        root = bam_roundtrip(make_clipped_scene("registered"))
    finally:
        registry.remove_node(registry.find_node(plane))

    loaded = root.find("model").get_attrib(core.ClipPlaneAttrib)
    made = core.ClipPlaneAttrib.make().add_on_plane(plane)
    assert loaded.get_on_plane(0) == plane
    assert made.this == loaded.this


def test_clipplaneattrib_bam_registry_off_reload():
    # Loading the same bam several times, with an off plane that's in the
    # AttribNodeRegistry, should yield the same ClipPlaneAttrib every time.
    plane = core.NodePath(core.PlaneNode("registered_off", core.LPlane(0, 0, 1, 0)))

    registry = core.AttribNodeRegistry.get_global_ptr()
    registry.add_node(plane)
    try:
        root = core.NodePath("root")
        root.attach_new_node("model").set_clip_plane_off(plane)
        data = root.encode_to_bam_stream()

        loaded = [core.NodePath.decode_from_bam_stream(data) for _ in range(10)]
    finally:
        registry.remove_node(registry.find_node(plane))

    attribs = [np.find("model").get_attrib(core.ClipPlaneAttrib) for np in loaded]
    made = core.ClipPlaneAttrib.make().add_off_plane(plane)
    for attrib in attribs:
        assert attrib.get_off_plane(0) == plane
        assert attrib.this == made.this

    del attribs, made, loaded

    core.RenderState.garbage_collect()
    core.RenderAttrib.garbage_collect()
    assert core.RenderAttrib.validate_attribs()
    assert core.RenderState.validate_states()
