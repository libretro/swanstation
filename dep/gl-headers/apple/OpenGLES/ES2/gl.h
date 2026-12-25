/* Apple has the headers of OpenGL 4.1 and OpenGL ES 3.0 at most. The core
 * finds its entry points at run time and needs the names of later versions
 * too: the bundled headers, as on the other platforms. libretro-common
 * includes this name on iOS and tvOS. */
#include <GL/gl.h>
#include <GL/glext.h>
