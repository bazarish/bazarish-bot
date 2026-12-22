// Bazarish project (c) 2026
#include "GroupCopy.hpp"

#include <array>
#include <cstddef>
#include <iterator>
#include <stdexcept>

namespace bazarish::bot {

namespace {

constexpr std::size_t kLanguageCount = std::size(kGroupLanguages);

struct Entry {
    Copy key;
    std::array<const char*, kLanguageCount> texts;
};

const Entry kEntries[] = {
    {Copy::eAskName, {"Choose your name in this chat.", "Выберите имя в этом чате.", "Elige tu nombre en este chat.", "请为自己在这个聊天中取一个名字。", "اختر اسمك في هذه الدردشة."}},
    {Copy::eNameTaken, {"That name is taken. Choose another.", "Имя занято. Выберите другое.", "Ese nombre está ocupado. Elige otro.", "这个名字已被占用，请换一个。", "هذا الاسم مأخوذ. اختر اسمًا آخر."}},
    {Copy::eNameRefused, {"That name is not allowed. Choose another.", "Такое имя недопустимо. Выберите другое.", "Ese nombre no está permitido. Elige otro.", "这个名字不可用，请换一个。", "هذا الاسم غير مسموح. اختر اسمًا آخر."}},
    {Copy::eOfferedNameTaken, {"The name %1 is taken. Choose another.", "Имя %1 занято. Выберите другое.", "El nombre %1 está ocupado. Elige otro.", "名字 %1 已被占用，请换一个。", "الاسم ⁦%1⁩ مأخوذ. اختر اسمًا آخر."}},
    {Copy::eOfferedNameRefused, {"The name %1 is not allowed. Choose another.", "Имя %1 недопустимо. Выберите другое.", "El nombre %1 no está permitido. Elige otro.", "名字 %1 不可用，请换一个。", "الاسم ⁦%1⁩ غير مسموح. اختر اسمًا آخر."}},
    {Copy::eAwaitingApproval, {"Your request is waiting for an admin.", "Заявка ждёт решения админа.", "Tu solicitud espera a un administrador.", "你的申请正在等待管理员处理。", "طلبك بانتظار أحد المشرفين."}},
    {Copy::eDeclined, {"Your request was declined.", "Заявка отклонена.", "Tu solicitud fue rechazada.", "你的申请被拒绝了。", "رُفض طلبك."}},
    {Copy::eExcluded, {"You were excluded from the group.", "Вас исключили из группы.", "Te excluyeron del grupo.", "你已被移出群组。", "تم استبعادك من المجموعة."}},
    {Copy::eNotMember, {"You are not in the group. Any message here asks to join.", "Вы не в группе. Любое сообщение здесь - просьба о вступлении.", "No estás en el grupo. Cualquier mensaje aquí es una solicitud de ingreso.", "你不在群组中。在此发送任何消息即为申请加入。", "لست في المجموعة. أي رسالة هنا هي طلب انضمام."}},
    {Copy::eBlocked, {"You were blocked in the group.", "Вас заблокировали в группе.", "Te bloquearon en el grupo.", "你已被群组屏蔽。", "حُظرت في المجموعة."}},
    {Copy::eWantsToJoin, {"%1 wants to join.\n%2", "%1 хочет вступить.\n%2", "%1 quiere unirse.\n%2", "%1 想要加入。\n%2", "⁦%1⁩ يريد الانضمام.\n⁦%2⁩"}},
    {Copy::eAllowedBy, {"%1: allowed by %2.", "%1: одобрено админом %2.", "%1: aceptado por %2.", "%1：已由 %2 批准。", "⁦%1⁩: وافق عليه ⁦%2⁩."}},
    {Copy::eDeclinedBy, {"%1: declined by %2.", "%1: отклонено админом %2.", "%1: rechazado por %2.", "%1：已由 %2 拒绝。", "⁦%1⁩: رفضه ⁦%2⁩."}},
    {Copy::eAllowed, {"%1: allowed.", "%1: одобрено.", "%1: aceptado.", "%1：已批准。", "⁦%1⁩: تمت الموافقة."}},
    {Copy::eDeclinedCard, {"%1: declined.", "%1: отклонено.", "%1: rechazado.", "%1：已拒绝。", "⁦%1⁩: تم الرفض."}},
    {Copy::eAsksYou, {"%1 asks you to write.\n%2", "%1 просит написать лично.\n%2", "%1 te pide que le escribas.\n%2", "%1 请你私下写信。\n%2", "⁦%1⁩ يطلب أن تراسله مباشرة.\n⁦%2⁩"}},
    {Copy::eContactSent, {"Your contact request was sent to %1.", "Ваш запрос в контакты отправлен: %1.", "Tu solicitud de contacto se envió a %1.", "你的联系请求已发送给 %1。", "أُرسل طلب التواصل إلى ⁦%1⁩."}},
    {Copy::eContactRefused, {"%1 does not accept contact requests.", "%1 не принимает запросы контакта.", "%1 no acepta solicitudes de contacto.", "%1 不接受联系请求。", "⁦%1⁩ لا يقبل طلبات التواصل."}},
    {Copy::eAdminGranted, {"You are an admin now.", "Теперь вы админ.", "Ahora tienes rol de administrador.", "你现在是管理员。", "أصبحت مشرفًا."}},
    {Copy::eAdminRevoked, {"You are no longer an admin.", "Вы больше не админ.", "Ya no tienes rol de administrador.", "你不再是管理员。", "لم تعد مشرفًا."}},
    {Copy::ePostingClosed, {"Only admins post here.", "Писать здесь могут только админы.", "Aquí solo publican los administradores.", "这里只有管理员可以发言。", "النشر هنا للمشرفين فقط."}},
    {Copy::eTooLarge, {"Too large to relay.", "Слишком большое для пересылки.", "Demasiado grande para reenviarlo.", "内容太大，无法转发。", "أكبر من أن يُعاد إرساله."}},
    {Copy::eTooFast, {"Too many posts. Wait a minute.", "Слишком много сообщений. Подождите минуту.", "Demasiadas publicaciones. Espera un minuto.", "发言太频繁，请稍等一分钟。", "منشورات كثيرة جدًا. انتظر دقيقة."}},
    {Copy::eButtonAllow, {"Allow", "Разрешить", "Permitir", "允许", "سماح"}},
    {Copy::eButtonDecline, {"Decline", "Отклонить", "Rechazar", "拒绝", "رفض"}},
    {Copy::eButtonContactOn, {"Accept contact requests", "Принимать запросы контакта", "Aceptar solicitudes de contacto", "接受联系请求", "قبول طلبات التواصل"}},
    {Copy::eButtonContactOff, {"Refuse contact requests", "Не принимать запросы контакта", "Rechazar solicitudes de contacto", "拒绝联系请求", "رفض طلبات التواصل"}},
    {Copy::eSettings, {"Your name in this group: %1.", "Ваше имя в группе: %1.", "Tu nombre en este grupo: %1.", "你在本群的名字：%1。", "اسمك في هذه المجموعة: ⁦%1⁩."}},
    {Copy::eButtonRename, {"Change name", "Сменить имя", "Cambiar nombre", "更改名字", "تغيير الاسم"}},
    {Copy::eAskNewName, {"Send your new name.", "Пришлите новое имя.", "Envía tu nuevo nombre.", "请发送你的新名字。", "أرسل اسمك الجديد."}},
    {Copy::eRenamed, {"Your name is now %1.", "Теперь вас зовут %1.", "Ahora te llamas %1.", "你现在的名字是 %1。", "اسمك الآن ⁦%1⁩."}},
};

std::size_t languageIndex(const std::string& language)
{
    for (std::size_t index = 0; index < kLanguageCount; ++index) {
        if (language == kGroupLanguages[index]) {
            return index;
        }
    }
    throw std::runtime_error("the group language is one of en, ru, es, zh, ar");
}

}  // namespace

std::string copyText(
    const std::string& language, const Copy key, const std::vector<std::string>& values)
{
    const std::size_t index = languageIndex(language);
    for (const Entry& entry : kEntries) {
        if (entry.key != key) {
            continue;
        }
        if (entry.texts[index] == nullptr || *entry.texts[index] == '\0') {
            throw std::runtime_error("group copy: a key has no text in " + language);
        }
        std::string text = entry.texts[index];
        for (std::size_t value = 0; value < values.size(); ++value) {
            std::string mark("%");
            mark += std::to_string(value + 1);
            for (std::size_t at = text.find(mark); at != std::string::npos;
                 at = text.find(mark, at + values[value].size())) {
                text.replace(at, mark.size(), values[value]);
            }
        }
        return text;
    }
    throw std::runtime_error("group copy: no text for a key");
}

}  // namespace bazarish::bot
