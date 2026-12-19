"""Direct GL imports must resolve by name even if the game never calls eglGetProcAddress."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / 'engine/gfx/vk_android/vka_gl.c'

# Compile the forwards with a recorder in place of the system GLES library.
BEFORE = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef unsigned GLenum, GLuint;
typedef int GLint, GLsizei;
typedef char GLchar;
typedef float GLfloat;
#define HOOK(name, ret, ...) static ret h_##name(__VA_ARGS__)
#define FP_IN
#define FP_OUT
#define GRED(...) assert(0)
static const char *want;
static void *entry;
#define sym(name) (assert(!strcmp(want, name)), entry)
static int calls;
static int attrib(unsigned p, const char *s) { calls++; assert(p == 7 && !strcmp(s, "pos")); return -1; }
static void face(unsigned m) { calls++; assert(m == 0x0901); }
static void iv(int l, int n, const int *v) { calls++; assert(l == 3 && n == 1 && *v == 5); }
static void matrix(int l, int n, uint32_t t, const float *v) { calls++; assert(l == 4 && n == 1 && !t && *v == 6); }
"""
AFTER = r"""
int main(void) {
    int i[4] = {5}; float m[9] = {6};
    want = "glGetAttribLocation"; entry = attrib; assert(h_glGetAttribLocation(7, "pos") == -1);
    want = "glFrontFace"; entry = face; h_glFrontFace(0x0901);
    entry = iv;
    want = "glUniform2iv"; h_glUniform2iv(3, 1, i);
    want = "glUniform3iv"; h_glUniform3iv(3, 1, i);
    want = "glUniform4iv"; h_glUniform4iv(3, 1, i);
    entry = matrix;
    want = "glUniformMatrix2fv"; h_glUniformMatrix2fv(4, 1, 0, m);
    want = "glUniformMatrix3fv"; h_glUniformMatrix3fv(4, 1, 0, m);
    assert(calls == 7);
}
"""


class DirectGL(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_imports(self):
        names = re.findall(r'h_(gl\w+)\(', AFTER)
        rows = [line for line in SOURCE.read_text().splitlines()
                if line.startswith(('#define FWD(', '#define FWDV(', '#define UNPAREN('))
                or (line.startswith('FWD') and any(name + ',' in line for name in names))]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'imports'
            subprocess.run(['cc', '-std=c11', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=BEFORE + '\n'.join(rows) + AFTER, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == '__main__':
    unittest.main()
