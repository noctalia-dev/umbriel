// Writeup: https://madebyevan.com/shaders/fast-rounded-rectangle-shadows/

float gaussian(float x, float sigma) {
  const float pi = 3.141592653589793;
  return exp(-(x * x) / (2.0 * sigma * sigma)) / (sqrt(2.0 * pi) * sigma);
}

// approximates the error function, needed for the gaussian integral
vec2 erf(vec2 x) {
  vec2 s = sign(x), a = abs(x);
  x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
  x *= x;
  return s - s / (x * x);
}

float umbriel_corner_circle_weight(float r, float half_min);
float umbriel_corner_exponent(float circle);
float umbriel_smooth_corner_extent(float r, float half_min, float circle);

// return the blurred mask along the x dimension, following the corner contour of corner_alpha.frag
float roundedBoxShadowX(float x, float y, float sigma, float corner, vec2 halfSize) {
  float curved = halfSize.x;
  if (corner > 0.0) {
    float half_min = min(halfSize.x, halfSize.y);
    float circle = umbriel_corner_circle_weight(corner, half_min);
    if (circle >= 1.0) {
      float cr = min(corner, half_min);
      float delta = min(halfSize.y - cr - abs(y), 0.0);
      curved = halfSize.x - cr + sqrt(max(0.0, cr * cr - delta * delta));
    } else {
      float extent = umbriel_smooth_corner_extent(corner, half_min, circle);
      float t = min(-min(halfSize.y - extent - abs(y), 0.0) / extent, 1.0);
      if (circle <= 0.0) {
        float t2 = t * t;
        curved = halfSize.x - extent + extent * sqrt(sqrt(max(0.0, 1.0 - t2 * t2)));
      } else {
        float exp_p = umbriel_corner_exponent(circle);
        float tp = t > 0.0 ? pow(t, exp_p) : 0.0;
        float base = max(0.0, 1.0 - tp);
        curved = halfSize.x - extent + extent * (base > 0.0 ? pow(base, 1.0 / exp_p) : 0.0);
      }
    }
  }
  vec2 integral = 0.5 + 0.5 * erf((x + vec2(-curved, curved)) * (sqrt(0.5) / sigma));
  return integral.y - integral.x;
}

// return the mask for the shadow of a box from lower to upper
float roundedBoxShadow(vec2 lower, vec2 upper, vec2 point, float sigma, float corner_radius) {
  // Center everything to make the math easier
  vec2 center = (lower + upper) * 0.5;
  vec2 halfSize = (upper - lower) * 0.5;
  point -= center;

  // The signal is only non-zero in a limited range, so don't waste samples
  float low = point.y - halfSize.y;
  float high = point.y + halfSize.y;
  float start = clamp(-3.0 * sigma, low, high);
  float end = clamp(3.0 * sigma, low, high);

  // Accumulate samples (we can get away with surprisingly few samples)
  float step = (end - start) / 4.0;
  float y = start + step * 0.5;
  float value = 0.0;
  for (int i = 0; i < 4; i++) {
    value += roundedBoxShadowX(point.x, point.y - y, sigma, corner_radius, halfSize) * gaussian(y, sigma) * step;
    y += step;
  }

  return value;
}
