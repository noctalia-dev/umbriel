#pragma once

#include <cassert>
#include <memory>
#include <utility>

namespace umbriel {

  // Holds a component the server constructs once its collaborators exist. The object's address is fixed from the start,
  // so components that refer to each other can take plain references whichever of them is built first.
  template <typename T> class Late {
  public:
    Late() {}
    ~Late() { reset(); }

    Late(const Late&) = delete;
    Late& operator=(const Late&) = delete;

    template <typename... Args> T& emplace(Args&&... args) {
      assert(!m_alive);
      std::construct_at(std::addressof(m_value), std::forward<Args>(args)...);
      m_alive = true;
      return m_value;
    }
    // Ends the object's life. Nothing may use a reference to it afterwards.
    void reset() {
      if (m_alive) {
        m_alive = false;
        std::destroy_at(std::addressof(m_value));
      }
    }

    bool alive() const { return m_alive; }
    // Usable to refer to the object at any time, and to use it while it is alive.
    T& ref() { return m_value; }
    const T& ref() const { return m_value; }
    T* operator->() {
      assert(m_alive);
      return std::addressof(m_value);
    }
    const T* operator->() const {
      assert(m_alive);
      return std::addressof(m_value);
    }
    T& operator*() {
      assert(m_alive);
      return m_value;
    }
    const T& operator*() const {
      assert(m_alive);
      return m_value;
    }

  private:
    union {
      T m_value;
    };
    bool m_alive = false;
  };

} // namespace umbriel
