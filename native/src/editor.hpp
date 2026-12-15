#pragma once
#include "app.h"
#include "operations.hpp"

namespace editor_ui {
inline auto tokenize(slint::SharedString value) {
    static const std::set<std::string_view> words{
        "if","else","elif","fi","then","case","esac","for","in","return","while","do","done",
        "echo","export","local","function","class","def","from","import","let","var","const","int",
        "void","bool","auto","float","static","new","public","private","true","false","null","None",
        "True","False","try","catch","finally","except","throw","using","namespace","include","package",
        "switch","break","continue","extends","async","await","val","fun","struct","string","double"
    };
    std::string_view s(value);
    std::vector<Token> out;
    size_t plain=0;
    auto emit=[&](size_t start,size_t end,int style) {
        if (end>start) out.push_back({.value=slint::SharedString(s.substr(start,end-start)),.style=style});
    };
    for (size_t i=0;i<s.size() && out.size()<256;) {
        size_t start=i;
        unsigned char c=s[i++];
        int style=0;
        if (c=='#' || (c=='/' && i<s.size() && s[i]=='/')) {
            style=3; i=s.size();
        } else if (c=='"' || c=='\'' || c==96) {
            style=2;
            while (i<s.size()) {
                auto d=s[i++];
                if (d=='\\' && i<s.size()) ++i;
                else if (d==c) break;
            }
        } else if (std::isalnum(c) || c=='_') {
            while (i<s.size() && (std::isalnum((unsigned char)s[i]) || s[i]=='_')) ++i;
            if (std::isdigit(c)) style=4;
            else if (words.contains(s.substr(start,i-start))) style=1;
        }
        if (style) {
            emit(plain,start,0);
            emit(start,i,style);
            plain=i;
        }
    }
    emit(plain,s.size(),0);
    return std::make_shared<slint::VectorModel<Token>>(out);
}

struct Search {
    std::string term;
    size_t begin=std::string::npos, cursor=0;
    void reset() { term.clear(); begin=std::string::npos; cursor=0; }
    void run(const App &ui,int mode) {
        std::string text(ui.get_draft()), keyword(ui.get_needle()), replacement(ui.get_replacement());
        if (keyword.empty() || (ui.get_readonly() && mode)) return;
        if (term!=keyword) { reset(); term=keyword; }
        auto too_big=[&] { ui.set_find_label(ui.get_language()?"Result exceeds 4 MiB":"替换结果超过 4 MiB"); };
        if (mode==2) {
            std::string next;
            size_t start=0,count=0;
            for (;;) {
                auto pos=text.find(term,start);
                if (pos==text.npos) break;
                next.append(text,start,pos-start);
                if (next.size()+replacement.size()>files::limit) return too_big();
                next+=replacement;
                start=pos+term.size();
                ++count;
            }
            next.append(text,start);
            if (next.size()>files::limit) return too_big();
            if (count) ui.set_draft(slint::SharedString(next));
            ui.set_syntax(false);
            ui.set_find_label(slint::SharedString((ui.get_language()?"Replaced: ":"已替换 ")+std::to_string(count)));
            reset();
            return;
        }
        if (mode!=1 || begin>=text.size() || text.compare(begin,term.size(),term)!=0) {
            begin=text.find(term,cursor);
            if (begin==text.npos) begin=text.find(term);
        }
        if (begin==text.npos) { ui.set_find_label(ui.get_language()?"No matches":"未找到匹配项"); return; }
        if (mode==1) {
            if (text.size()-term.size()+replacement.size()>files::limit) return too_big();
            text.replace(begin,term.size(),replacement);
            ui.set_draft(slint::SharedString(text));
        }
        auto line=1+std::count(text.begin(),text.begin()+begin,'\n');
        cursor=begin+(mode==1?replacement.size():term.size());
        ui.invoke_highlight(int(begin),int(cursor));
        ui.set_find_label(slint::SharedString((ui.get_language()?"Line ":"行 ")+std::to_string(line)));
        if (mode==1) begin=text.npos;
    }
};
}
