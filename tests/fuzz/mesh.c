#include "fuzz.h"
#include "mesh.h"

/* The first byte picks the kind of file. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	static const char *const names[] = {"a.stl", "a.obj", "a.ply", "a.gltf", "a.glb"};
	if (size == 0) {
		return 0;
	}
	const char *path = fuzz_file(names[data[0] % 5], data + 1, size - 1);
	struct meshdata mesh;
	char error[256];
	if (mesh_load(path, &mesh, error, sizeof(error))) {
		mesh_free(&mesh);
	}
	return 0;
}
