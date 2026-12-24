#include <gtest/gtest.h>

#include "entity/media/ObjLoader.hpp"

using namespace entity;

namespace {
const char* const kTriangle =
    "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 1\nvn 1 0 0\n";
MeshData load(const std::string& faces) {
    return ObjLoader::loadFromString(kTriangle + faces, "test");
}
}  // namespace

TEST(ObjLoader, NormalsWithoutTextureCoordinates) {
    const MeshData mesh = load("f 1//2 2//2 3//2\n");
    ASSERT_EQ(mesh.vertices.size(), 3u);
    EXPECT_FLOAT_EQ(mesh.vertices[1].position[0], 1.0f);
    EXPECT_FLOAT_EQ(mesh.vertices[1].normal[0], 1.0f);
    EXPECT_FLOAT_EQ(mesh.vertices[1].texCoord[0], 0.0f);  // not normal 2's number
}

TEST(ObjLoader, IndicesFromTheEnd) {
    const MeshData mesh = load("f -3/-3/-2 -2/-2/-2 -1/-1/-2\n");
    ASSERT_EQ(mesh.vertices.size(), 3u);
    EXPECT_FLOAT_EQ(mesh.vertices[1].position[0], 1.0f);
    EXPECT_FLOAT_EQ(mesh.vertices[1].texCoord[0], 1.0f);
    EXPECT_FLOAT_EQ(mesh.vertices[1].normal[2], 1.0f);
}

TEST(ObjLoader, LineGoesOn) {
    EXPECT_EQ(load("f 1 2 \\\r\n 3\r\n").vertices.size(), 3u);
}

TEST(ObjLoader, BadIndicesGiveNoMesh) {
    for (const char* face : {"f 1 2 x\n", "f 1 2 3/\\/1\n", "f 1 2 99999999999\n", "f 1/1/1/1 2 3\n"}) {
        EXPECT_TRUE(load(face).vertices.empty()) << face;
    }
}
