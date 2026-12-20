#pragma once

#include <algorithm>
#include <cassert>
#include <typeinfo>

namespace pulsenet {

// 通用类型擦除容器，用于挂接连接协议上下文
class Any {
private:
    class holder {
    public:
        virtual ~holder() {}
        virtual const std::type_info &type() = 0;
        virtual holder *clone() = 0;
    };

    template <class T>
    class placeholder : public holder {
    public:
        explicit placeholder(const T &val) : _val(val) {}
        virtual const std::type_info &type() override { return typeid(T); }
        virtual holder *clone() override { return new placeholder(_val); }

    public:
        T _val;
    };

    holder *_content;

public:
    Any() : _content(nullptr) {}

    template <class T>
    Any(const T &val) : _content(new placeholder<T>(val)) {}

    Any(const Any &other) : _content(other._content ? other._content->clone() : nullptr) {}

    ~Any() { delete _content; }

    Any &swap(Any &other) {
        std::swap(_content, other._content);
        return *this;
    }

    template <class T>
    T *get() {
        if (_content == nullptr || typeid(T) != _content->type()) {
            return nullptr;
        }
        return &static_cast<placeholder<T> *>(_content)->_val;
    }

    template <class T>
    Any &operator=(const T &val) {
        Any(val).swap(*this);
        return *this;
    }

    Any &operator=(const Any &other) {
        Any(other).swap(*this);
        return *this;
    }
};

}  // namespace pulsenet
