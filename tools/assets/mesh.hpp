// Models from other programs, to replace one of the game's: COLLADA (.dae, as Blender and model rippers
// write it) and Wavefront OBJ. Only the shape is read (triangles, corners, texture coordinates, normals,
// the material name of each part); textures and effects stay the game's.
#pragma once

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace assets {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

struct MeshPart {
    std::string material;
    // Per triangle: indices into the mesh's positions, uvs and normals (-1: none), in drawing order.
    std::vector<std::array<int, 3>> pos, uv, nrm;
};

struct Mesh {
    std::vector<Vec3> positions, normals;
    std::vector<std::array<double, 2>> uvs;
    std::vector<MeshPart> parts;
    size_t triangles() const;
};

// COLLADA 1.4/1.5: every <instance_geometry> of the visual scene with its node transforms (matrix,
// translate, rotate, scale), triangles, polylist and polygons (n-gons as fans), Z_UP and X_UP turned to
// Y_UP. False with a reason if there is no shape in it.
bool parse_dae(const std::string& text, Mesh& out, std::string& error);
// OBJ: v, vt, vn, f (n-gons as fans, negative indices), usemtl.
bool parse_obj(const std::string& text, Mesh& out, std::string& error);
// By the file's extension (.dae or .obj).
bool load_mesh(const std::filesystem::path& file, Mesh& out, std::string& error);

// Leaves out parts that repeat an earlier part exactly (the same triangles at the same places): models made
// for other consoles often draw one shape twice with two effects. Returns how many went.
int drop_repeated_parts(Mesh& m);
void mesh_bounds(const Mesh& m, Vec3& lo, Vec3& hi);
// Signed volume from the order of the triangles' corners (positive: counter-clockwise seen from outside).
double mesh_volume(const Mesh& m);
// Normals where a part has none: per corner position, from the triangles around it weighted by their area,
// pointing out of the shape (by the sign of its volume).
void smooth_normals(Mesh& m);

}  // namespace assets
