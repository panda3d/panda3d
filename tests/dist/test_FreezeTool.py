from direct.dist.FreezeTool import Freezer, PandaModuleFinder
import pytest
import os
import sys
import subprocess
import platform


def test_Freezer_moduleSuffixes():
    freezer = Freezer()

    for suffix, mode, type in freezer.moduleSuffixes:
        if type == 2: # imp.PY_SOURCE
            assert mode == 'rb'


def test_Freezer_getModulePath_getModuleStar(tmpdir):
    # Package 1 can be imported
    package1 = tmpdir.join("package1")
    package1.mkdir()
    package1.join("submodule1.py").write("")
    package1.join("__init__.py").write("")

    # Package 2 can not be imported
    package2 = tmpdir.join("package2")
    package2.mkdir()
    package2.join("submodule2.py").write("")
    package2.join("__init__.py").write("raise ImportError\n")

    # Module 1 can be imported
    tmpdir.join("module1.py").write("")

    # Module 2 can not be imported
    tmpdir.join("module2.py").write("raise ImportError\n")

    # Module 3 has a custom __path__ and __all__
    tmpdir.join("module3.py").write("__path__ = ['foobar']\n__all__ = ['test']\n")

    backup = sys.path
    try:
        # Don't fail if first item on path does not exist
        sys.path = [str(tmpdir.join("nonexistent")), str(tmpdir)]

        freezer = Freezer()
        assert freezer.getModulePath("nonexist") == None
        assert freezer.getModulePath("package1") == [str(package1)]
        assert freezer.getModulePath("package2") == [str(package2)]
        assert freezer.getModulePath("package1.submodule1") == None
        assert freezer.getModulePath("package1.nonexist") == None
        assert freezer.getModulePath("package2.submodule2") == None
        assert freezer.getModulePath("package2.nonexist") == None
        assert freezer.getModulePath("module1") == None
        assert freezer.getModulePath("module2") == None
        assert freezer.getModulePath("module3") == ['foobar']

        assert freezer.getModuleStar("nonexist") == None
        assert freezer.getModuleStar("package1") == ['submodule1']
        assert freezer.getModuleStar("package2") == ['submodule2']
        assert freezer.getModuleStar("package1.submodule1") == None
        assert freezer.getModuleStar("package1.nonexist") == None
        assert freezer.getModuleStar("package2.submodule2") == None
        assert freezer.getModuleStar("package2.nonexist") == None
        assert freezer.getModuleStar("module1") == None
        assert freezer.getModuleStar("module2") == None
        assert freezer.getModuleStar("module3") == ['test']
    finally:
        sys.path = backup


def _find_deploy_stub(use_console=True):
    try:
        # If installed as a wheel
        import panda3d_tools
        bin_dir = os.path.dirname(panda3d_tools.__file__)
    except:
        import panda3d
        bin_dir = os.path.join(os.path.dirname(os.path.dirname(panda3d.__file__)), 'bin')

    if sys.platform == 'win32':
        suffix = '.exe'
    else:
        suffix = ''

    if not use_console:
        stub_file = os.path.join(bin_dir, 'deploy-stubw' + suffix)

    if use_console or not os.path.isfile(stub_file):
        stub_file = os.path.join(bin_dir, 'deploy-stub' + suffix)

    if not os.path.isfile(stub_file):
        pytest.skip("Unable to find deploy-stub executable")

    return stub_file, bin_dir


def _run_runtime(target, bin_dir):
    env = None
    if sys.platform == "win32":
        env = dict(os.environ)
        if not os.environ.get('PATH'):
            env['PATH'] = bin_dir
        else:
            env['PATH'] = bin_dir + os.pathsep + os.environ['PATH']

    output = subprocess.check_output(target, env=env)
    return output.replace(b'\r\n', b'\n')


@pytest.mark.parametrize("use_console", (False, True))
def test_Freezer_generateRuntimeFromStub(tmpdir, use_console):
    stub_file, bin_dir = _find_deploy_stub(use_console)
    suffix = '.exe' if sys.platform == 'win32' else ''
    target = str(tmpdir.join('stubtest' + suffix))

    freezer = Freezer()
    freezer.addModule('site', filename='site.py', text='import sys\nsys.frozen=True')
    freezer.addModule('module2', filename='module2.py', text='print("Module imported")')
    freezer.addModule('__main__', filename='main.py', text='import module2\nprint("Hello world")')
    assert '__main__' in freezer.modules

    freezer.done(addStartupModules=True)
    assert '__main__' in dict(freezer.getModuleDefs())

    with open(stub_file, 'rb') as stub:
        freezer.generateRuntimeFromStub(target, stub, use_console)

    if sys.platform == 'darwin' and platform.machine().lower() == 'arm64':
        # Not supported; see #1348
        return

    output = _run_runtime(target, bin_dir)
    assert output == b'Module imported\nHello world\n'


@pytest.mark.skipif(sys.version_info < (3,), reason="Python 2 has different frozen module semantics")
def test_Freezer_frozen_module_file_path(tmpdir):
    # Frozen modules and packages should have __file__ set to the executable
    # by the site.py that build_apps injects; see #1913.  Frozen packages
    # should have an empty __path__, so that the path-based finders don't go
    # looking for submodules in the stdlib dir of the build machine.
    pytest.importorskip('setuptools')
    from direct.dist.commands import SITE_PY

    stub_file, bin_dir = _find_deploy_stub()
    suffix = '.exe' if sys.platform == 'win32' else ''
    target = str(tmpdir.join('filetest' + suffix))

    src = tmpdir.join('src')
    src.mkdir()
    src.join('testmod.py').write('')
    pkg = src.join('testpkg')
    pkg.mkdir()
    pkg.join('__init__.py').write('')
    pkg.join('submod.py').write('')

    freezer = Freezer(path=[str(src)] + sys.path)
    freezer.addModule('site', filename='site.py', text=SITE_PY)
    freezer.addModule('testmod')
    freezer.addModule('testpkg')
    freezer.addModule('testpkg.submod')
    freezer.addModule('__main__', filename='main.py', text=(
        'import sys, codecs, encodings, testmod, testpkg, testpkg.submod\n'
        'print(sys.executable)\n'
        'print(testmod.__file__)\n'
        'print(testpkg.__file__)\n'
        'print(testpkg.submod.__file__)\n'
        'print(list(testpkg.__path__))\n'
        'print(getattr(codecs, "__file__", sys.executable))\n'
        'print(list(encodings.__path__))\n'
    ))
    freezer.done(addStartupModules=True)
    with open(stub_file, 'rb') as stub:
        freezer.generateRuntimeFromStub(target, stub, True)

    if sys.platform == 'darwin' and platform.machine().lower() == 'arm64':
        # Not supported; see #1348
        return

    lines = _run_runtime(target, bin_dir).decode().splitlines()
    assert len(lines) == 7
    executable = lines[0]
    assert lines[1:4] == [executable] * 3
    assert lines[4] == '[]'
    assert lines[5] == executable
    assert lines[6] == '[]'
