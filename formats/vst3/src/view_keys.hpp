#pragma once
#include <keel/ui/core/scene.hpp>
#include <pluginterfaces/base/keycodes.h>
#include <array>
#include <utility>

namespace keel::formats::vst3 {
class ViewKeys {
public:
    bool dispatch(ui::Scene& scene,Steinberg::char16 character,Steinberg::int16 code,Steinberg::int16 modifiers,bool down) {
        ui::KeyEvent event;event.kind=down ? ui::KeyKind::Down : ui::KeyKind::Up;
        event.key=key(character,code);event.modifiers.shift=(modifiers&Steinberg::kShiftKey)!=0;
        event.modifiers.control=(modifiers&Steinberg::kCommandKey)!=0;
        event.modifiers.command=event.modifiers.control;event.modifiers.alt=(modifiers&Steinberg::kAlternateKey)!=0;
        const auto index=static_cast<std::size_t>(event.key);const bool prior=held_[index];
        event.repeat=down && prior;held_[index]=down && event.key!=ui::Key::Unknown;
        const bool handled=scene.dispatchKey(event);
        if(!down) return handled;
        // A focused text field consumes the key-down of a character it types, so that no shortcut of the
        // product's runs for it (2026-11-27, the review of 2026-11-12, widgets F11); the character itself still
        // follows as its Text, as Windows' own WM_CHAR does after a WM_KEYDOWN.
        const bool typing=handled && focusTypes(scene);
        if((handled && !typing) || event.modifiers.control || event.modifiers.alt || (modifiers&Steinberg::kControlKey)!=0) {high_=0;return handled;}
        if(character==0 && code==Steinberg::KEY_SPACE)character=u' ';
        if(character==0 && code>=Steinberg::VKEY_FIRST_ASCII && code<=255)character=Steinberg::VirtualKeyCodeToChar(static_cast<Steinberg::uint8>(code));
        std::uint32_t cp=character;
        auto* focus=scene.focused();
        if(cp>=0xd800 && cp<=0xdbff) {
            ui::SemanticNode node;if(focus)focus->describe(node);
            if(!focus || node.role!=ui::SemanticRole::TextField)return handled;
            high_=cp;surrogateFocus_=focus->semanticId();return true;
        }
        if(cp>=0xdc00 && cp<=0xdfff) {
            if(!high_ || !focus || focus->semanticId()!=surrogateFocus_){high_=0;return handled;}
            cp=0x10000+((high_-0xd800)<<10)+(cp-0xdc00);
        }
        high_=0;
        if(cp<0x20 || cp==0x7f)return handled; // a key the field took (Backspace) types nothing more
        event.kind=ui::KeyKind::Text;event.key=ui::Key::Unknown;
        if(cp<0x80) event.text[0]=static_cast<char>(cp);
        else if(cp<0x800) {event.text[0]=static_cast<char>(0xc0|(cp>>6));event.text[1]=static_cast<char>(0x80|(cp&63));}
        else if(cp<0x10000) {event.text[0]=static_cast<char>(0xe0|(cp>>12));event.text[1]=static_cast<char>(0x80|((cp>>6)&63));event.text[2]=static_cast<char>(0x80|(cp&63));}
        else {event.text[0]=static_cast<char>(0xf0|(cp>>18));event.text[1]=static_cast<char>(0x80|((cp>>12)&63));event.text[2]=static_cast<char>(0x80|((cp>>6)&63));event.text[3]=static_cast<char>(0x80|(cp&63));}
        return scene.dispatchKey(event) || handled;
    }
    void blur(ui::Scene& scene) {
        for(std::size_t i=1;i<held_.size();++i)if(held_[i]) {ui::KeyEvent event;event.kind=ui::KeyKind::Up;event.key=static_cast<ui::Key>(i);scene.key(event);}
        held_.fill(false);high_=0;scene.cancelPointer();scene.setFocus(nullptr);
    }
private:
    static bool focusTypes(ui::Scene& scene) {
        ui::SemanticNode node;
        auto* focus=scene.focused();
        if(focus==nullptr)return false;
        focus->describe(node);
        return node.role==ui::SemanticRole::TextField;
    }
    static ui::Key key(Steinberg::char16 character,Steinberg::int16 code) {
        using K=ui::Key;using namespace Steinberg;
        constexpr std::pair<int,K> special[]={{KEY_BACK,K::Backspace},{KEY_TAB,K::Tab},{KEY_RETURN,K::Enter},{KEY_ENTER,K::NumpadEnter},
            {KEY_ESCAPE,K::Escape},{KEY_SPACE,K::Space},{KEY_LEFT,K::Left},{KEY_RIGHT,K::Right},{KEY_UP,K::Up},{KEY_DOWN,K::Down},
            {KEY_HOME,K::Home},{KEY_END,K::End},{KEY_PAGEUP,K::PageUp},{KEY_PAGEDOWN,K::PageDown},{KEY_INSERT,K::Insert},{KEY_DELETE,K::Delete},
            {KEY_SHIFT,K::Shift},{KEY_CONTROL,K::Control},{KEY_ALT,K::Alt},{KEY_EQUALS,K::Equal},{KEY_ADD,K::NumpadAdd},
            {KEY_SUBTRACT,K::NumpadSubtract},{KEY_MULTIPLY,K::NumpadMultiply},{KEY_DIVIDE,K::NumpadDivide},{KEY_DECIMAL,K::NumpadDecimal}};
        for(const auto& [value,mapped]:special)if(code==value)return mapped;
        if(code>=KEY_F1 && code<=KEY_F12)return static_cast<K>(static_cast<int>(K::F1)+code-KEY_F1);
        if(code>=KEY_NUMPAD0 && code<=KEY_NUMPAD9)return static_cast<K>(static_cast<int>(K::Digit0)+code-KEY_NUMPAD0);
        auto c=static_cast<std::uint32_t>(character);
        if(code>=VKEY_FIRST_ASCII && code<=255)c=VirtualKeyCodeToChar(static_cast<uint8>(code));
        if(c>='a' && c<='z')c-=32;
        if(c>='A' && c<='Z')return static_cast<K>(static_cast<int>(K::A)+c-'A');
        if(c>='0' && c<='9')return static_cast<K>(static_cast<int>(K::Digit0)+c-'0');
        constexpr std::pair<char,K> symbols[]={{' ',K::Space},{'-',K::Minus},{'=',K::Equal},{',',K::Comma},{'.',K::Period},
            {'/',K::Slash},{'\\',K::Backslash},{';',K::Semicolon},{'\'',K::Quote},{'[',K::BracketLeft},{']',K::BracketRight},{'`',K::Grave}};
        for(const auto& [value,mapped]:symbols)if(c==static_cast<std::uint32_t>(value))return mapped;
        return K::Unknown;
    }
    std::array<bool,static_cast<std::size_t>(ui::Key::Count)> held_{};
    std::uint32_t high_=0;
    ui::SemanticId surrogateFocus_{};
};
}
