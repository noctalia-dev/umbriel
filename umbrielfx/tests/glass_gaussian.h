// Benchmark-only dense separable Gaussian, using Studio's radius/3 sigma and
// normalized weights. This is not a public pass API or a compositor path.
// Algorithm/reference: Charles Yin, Liquid Glass Studio, MIT (see fixtures).
static bool gaussian_comparison(
    struct fx_renderer* renderer, struct wlr_texture* source, const char* capture, int reduction, int window_width,
    int window_height
) {
  const int source_width = window_width + 144, source_height = window_height + 144;
  const int width = (source_width + reduction - 1) / reduction;
  const int height = (source_height + reduction - 1) / reduction;
  const int radius = 72 / reduction;
  const char* fragment = "precision highp float; varying vec2 v_texcoord; uniform sampler2D tex;"
                         "uniform vec2 step_uv; uniform int radius; uniform float weights[73];"
                         "void main() { vec4 c = texture2D(tex, v_texcoord) * weights[0];"
                         "for (int i=1; i<=72; i++) { if (i > radius) break;"
                         "vec2 d = float(i) * step_uv;"
                         "c += (texture2D(tex,v_texcoord+d)+texture2D(tex,v_texcoord-d))*weights[i]; }"
                         "gl_FragColor=c; }";
  GLuint program = link_program(fragment), textures[2], fbos[2], queries[2];
  if (!program) {
    return false;
  }
  glGenTextures(2, textures);
  glGenFramebuffers(2, fbos);
  renderer->procs.glGenQueriesEXT(2, queries);
  for (int i = 0; i < 2; i++) {
    glBindTexture(GL_TEXTURE_2D, textures[i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindFramebuffer(GL_FRAMEBUFFER, fbos[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      return false;
    }
  }
  glUseProgram(program);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_STENCIL_TEST);
  glViewport(0, 0, width, height);
  const float projection[9] = {2, 0, -1, 0, 2, -1, 0, 0, 1};
  const float crop[9] = {
      (float)source_width / source->width,
      0,
      56.0F / source->width,
      0,
      (float)source_height / source->height,
      56.0F / source->height,
      0,
      0,
      1
  };
  const float identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const float vertices[] = {0, 0, 1, 0, 0, 1, 1, 1};
  glUniformMatrix3fv(glGetUniformLocation(program, "proj"), 1, GL_FALSE, projection);
  glUniformMatrix3fv(glGetUniformLocation(program, "tex_proj"), 1, GL_FALSE, identity);
  glUniform1i(glGetUniformLocation(program, "tex"), 0);
  glUniform1i(glGetUniformLocation(program, "radius"), radius);
  float weights[73] = {0}, total = 0, sigma = radius / 3.0F;
  for (int i = 0; i <= radius; i++) {
    weights[i] = expf(-0.5F * i * i / (sigma * sigma));
    total += weights[i] * (i == 0 ? 1 : 2);
  }
  for (int i = 0; i <= radius; i++) {
    weights[i] /= total;
  }
  glUniform1fv(glGetUniformLocation(program, "weights"), 73, weights);
  GLint pos = glGetAttribLocation(program, "pos");
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glVertexAttribPointer(pos, 2, GL_FLOAT, GL_FALSE, 0, vertices);
  glEnableVertexAttribArray(pos);
  glActiveTexture(GL_TEXTURE0);
  double timings[100];
  for (int frame = -10; frame < 100; frame++) {
    glFinish();
    renderer->procs.glQueryCounterEXT(queries[0], GL_TIMESTAMP_EXT);
    for (int axis = 0; axis < 2; axis++) {
      glUniformMatrix3fv(glGetUniformLocation(program, "tex_proj"), 1, GL_FALSE, axis == 0 ? crop : identity);
      glBindFramebuffer(GL_FRAMEBUFFER, fbos[axis]);
      glBindTexture(GL_TEXTURE_2D, axis == 0 ? fx_get_texture(source)->tex : textures[0]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glUniform2f(
          glGetUniformLocation(program, "step_uv"), axis == 0 ? (float)reduction / source->width : 0,
          axis == 1 ? 1.0F / height : 0
      );
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    renderer->procs.glQueryCounterEXT(queries[1], GL_TIMESTAMP_EXT);
    glFinish();
    GLuint64 start, end;
    renderer->procs.glGetQueryObjectui64vEXT(queries[0], GL_QUERY_RESULT_EXT, &start);
    renderer->procs.glGetQueryObjectui64vEXT(queries[1], GL_QUERY_RESULT_EXT, &end);
    if (frame >= 0) {
      timings[frame] = (end - start) / 1e6;
    }
  }
  qsort(timings, 100, sizeof(*timings), compare_double);
  fprintf(
      stderr, "GAUSSIAN,%d,%d,%d,%.6f,%.6f,%llu\n", source_width, source_height, reduction, timings[50], timings[95],
      (unsigned long long)width * height * 8
  );
  uint8_t* pixels = malloc((size_t)width * height * 4);
  glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  char filename[4096];
  snprintf(filename, sizeof(filename), "%s.gaussian-%d.ppm", capture, reduction);
  FILE* file = fopen(filename, "wb");
  if (!file) {
    return false;
  }
  fprintf(file, "P6\n%d %d\n255\n", width, height);
  // Texture coordinate convention matches the source's top row at v=0.
  for (int i = 0; i < width * height; i++) {
    fwrite(pixels + i * 4, 1, 3, file);
  }
  fclose(file);
  free(pixels);
  glDisableVertexAttribArray(pos);
  glDeleteTextures(2, textures);
  glDeleteFramebuffers(2, fbos);
  glDeleteProgram(program);
  renderer->procs.glDeleteQueriesEXT(2, queries);
  return glGetError() == GL_NO_ERROR;
}
