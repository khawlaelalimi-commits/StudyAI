#include "apihandler.h"
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QRegularExpression>
#include <QProcess>
#include <QDir>
#include <QFile>

ApiHandler::ApiHandler(QObject* p) : QObject(p), m_nam(new QNetworkAccessManager(this)) {}
void ApiHandler::setApiKey(const QString& k)  { m_apiKey = k; }
void ApiHandler::setLanguage(const QString& l) { m_language = l; }

// ── Script Python built-in : gère stream\n ET stream\r\n ──
static const char* kPyExtract = R"PYEOF(
import sys, zlib, re

with open(sys.argv[1], 'rb') as f:
    data = f.read()

def decode_a85(b):
    b = b.strip()
    if b.endswith(b'~>'): b = b[:-2]
    out = bytearray()
    i = 0
    while i < len(b):
        c = b[i]
        if c in (32,9,10,13,12): i+=1; continue
        if c == ord('z'): out += b'\x00'*4; i+=1; continue
        grp = []
        while len(grp) < 5 and i < len(b):
            c2 = b[i]; i += 1
            if c2 in (32,9,10,13,12): continue
            if c2 == ord('~'): break
            grp.append(c2 - 33)
        if not grp: break
        pad = 5 - len(grp)
        while len(grp) < 5: grp.append(84)
        v = grp[0]*52200625 + grp[1]*614125 + grp[2]*7225 + grp[3]*85 + grp[4]
        out += v.to_bytes(4,'big')[:4-pad]
    return bytes(out)

text_parts = []

# Gere stream\r\n ET stream\n (PDFs Windows et Unix)
for m in re.finditer(rb'stream\r?\n(.*?)endstream', data, re.DOTALL):
    stream_raw = m.group(1)
    start = m.start()
    dict_raw = data[max(0,start-400):start]

    fm = re.search(rb'/Filter\s*(\[.*?\]|/\S+)', dict_raw)
    filters = re.findall(rb'/(\w+)', fm.group(1)) if fm else []

    # Ignorer images, fonts, colorspace
    skip_keys = [b'/Image', b'/ColorSpace', b'/Shading', b'/BaseFont',
                 b'/Type1', b'/TrueType', b'/CIDFont']
    if any(x in dict_raw for x in skip_keys): continue

    # Decoder
    content = stream_raw
    filters_str = b' '.join(filters)
    if b'ASCII85Decode' in filters_str or b'A85' in filters_str:
        content = decode_a85(content)
    if b'FlateDecode' in filters_str or b'Fl' in filters:
        try: content = zlib.decompress(content)
        except:
            try: content = zlib.decompress(content, -15)
            except: continue

    # Verifier que c'est un vrai flux de contenu
    if b'BT' not in content and b'Tj' not in content: continue

    try: c = content.decode('latin-1')
    except: continue

    # Extraire chaines litterales (...)
    for s in re.findall(r'\(([^)\\]*(?:\\.[^)\\]*)*)\)', c):
        s = re.sub(r'\\([0-7]{1,3})', lambda m: chr(int(m.group(1),8)), s)
        s = re.sub(r'\\(.)', lambda m: m.group(1), s)
        s = s.strip()
        if len(s) > 0:
            text_parts.append(s)

result = ' '.join(text_parts).strip()

# Verifier que ce n'est pas du texte PDF interne (structure)
pdf_keywords = ['FlateDecode','ASCII85','Helvetica','endobj','startxref',
                'xref','trailer','ProcSet','MediaBox','Resources']
keyword_count = sum(1 for k in pdf_keywords if k in result)
if keyword_count >= 3:
    result = ''  # C'est la structure PDF, pas le contenu

if len(result) > 50:
    print(result)
)PYEOF";

QString ApiHandler::extractText(const QByteArray& data) {
    if (!data.startsWith("%PDF")) return QString::fromUtf8(data);

    QString tmpPath = QDir::tempPath() + "/studyai_tmp.pdf";
    QFile f(tmpPath);
    f.open(QIODevice::WriteOnly);
    f.write(data);
    f.close();

    QString result;

    // Méthode 1 : pdftotext (Linux/Mac)
    {
        QProcess proc;
        proc.start("pdftotext", {"-enc","UTF-8",tmpPath,"-"});
        proc.waitForFinished(10000);
        QString r = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (r.length() > 100) result = r;
    }

    // Méthode 2 : Python built-in (zlib + re, aucun package requis)
    if (result.length() < 100) {
        QString pyPath = QDir::tempPath() + "/studyai_extract.py";
        QFile pf(pyPath);
        if (pf.open(QIODevice::WriteOnly)) { pf.write(kPyExtract); pf.close(); }

        for (const QString& cmd : QStringList{"python","python3","py"}) {
            QProcess proc;
            proc.start(cmd, {pyPath, tmpPath});
            if (proc.waitForFinished(20000)) {
                QString r = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
                if (r.length() > 100) { result = r; break; }
            }
        }
        QFile::remove(pyPath);
    }

    // Méthode 3 : pypdf (si installé)
    if (result.length() < 100) {
        QString pyPath2 = QDir::tempPath() + "/studyai_pypdf.py";
        QFile pf2(pyPath2);
        if (pf2.open(QIODevice::WriteOnly)) {
            pf2.write(
                "import sys\ntry:\n    from pypdf import PdfReader\n"
                "except ImportError:\n    from PyPDF2 import PdfReader\n"
                "r=PdfReader(sys.argv[1])\n"
                "print(' '.join(p.extract_text() or '' for p in r.pages))\n"
            );
            pf2.close();
        }
        for (const QString& cmd : QStringList{"python","python3","py"}) {
            QProcess proc;
            proc.start(cmd, {pyPath2, tmpPath});
            if (proc.waitForFinished(20000)) {
                QString r = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
                if (r.length() > 100) { result = r; break; }
            }
        }
        QFile::remove(pyPath2);
    }

    QFile::remove(tmpPath);

    if (result.length() < 100)
        return "Impossible d'extraire le texte du PDF. "
               "Vérifiez que le PDF contient du texte sélectionnable.";

    if (result.length() > 20000)
        result = result.left(20000) + "\n[Document tronqué.]";

    return result.simplified();
}

void ApiHandler::sendRequest(const QByteArray& data, const QString&,
                             FeatureType feature, int questionCount, int examMinutes,
                             const QString& difficulty)
{
    m_difficulty = difficulty;
    if (m_apiKey.isEmpty()) { emit errorOccurred("Clé API manquante."); return; }
    emit progressChanged(10);
    QString text = extractText(data);
    if (text.trimmed().isEmpty()) { emit errorOccurred("Texte vide."); return; }
    emit progressChanged(30);

    QString langStr = (m_language=="en")?"English":(m_language=="ar")?"Arabic":"French";
    QString prompt = buildPrompt(feature, questionCount, examMinutes)
                     + "\n\nIMPORTANT: Respond entirely in "+langStr+".\n\nDocument:\n---\n"+text+"\n---";

    QJsonArray messages;
    QJsonObject sys; sys["role"]="system";
    sys["content"]="Expert educational assistant. Respond ONLY with valid JSON. No markdown, no backticks.";
    messages.append(sys);
    QJsonObject user; user["role"]="user"; user["content"]=prompt;
    messages.append(user);

    QJsonObject body;
    body["model"]="llama-3.3-70b-versatile";
    body["messages"]=messages; body["max_tokens"]=4096; body["temperature"]=0.2;

    QUrl qurl("https://api.groq.com/openai/v1/chat/completions");
    QNetworkRequest req(qurl);
    req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    req.setRawHeader("Authorization",("Bearer "+m_apiKey).toUtf8());

    QNetworkReply* reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply,&QNetworkReply::downloadProgress,this,
            [this](qint64 r,qint64 t){if(t>0) emit progressChanged(50+int(45.0*r/t));});
    connect(reply,&QNetworkReply::finished,this,
            [this,reply,feature](){onReplyFinished(reply,feature);});
}

void ApiHandler::onReplyFinished(QNetworkReply* reply, FeatureType feature) {
    emit progressChanged(100); reply->deleteLater();
    QByteArray raw = reply->readAll();
    if (reply->error()!=QNetworkReply::NoError) {
        emit errorOccurred(QString("Erreur: %1\n%2").arg(reply->errorString(),QString::fromUtf8(raw).left(300)));
        return;
    }
    QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (doc.isNull()) { emit errorOccurred("Réponse invalide."); return; }
    QJsonObject err = doc.object()["error"].toObject();
    if (!err.isEmpty()) { emit errorOccurred("Erreur Groq: "+err["message"].toString()); return; }
    QJsonArray choices = doc.object()["choices"].toArray();
    if (choices.isEmpty()) { emit errorOccurred("Réponse vide."); return; }
    QString text = choices.first().toObject()["message"].toObject()["content"].toString().trimmed();
    if (text.startsWith("```")) {
        int nl=text.indexOf('\n'); if (nl!=-1) text=text.mid(nl+1);
        if (text.endsWith("```")) text.chop(3); text=text.trimmed();
    }
    emit responseReady(feature,text);
}

QString ApiHandler::buildPrompt(FeatureType feature, int questionCount, int examMinutes) const {
    switch(feature) {
    case FeatureType::Resume:
        return R"(Generate a complete summary. JSON only:
{"titre":"...","introduction":"...","sections":[{"titre":"...","contenu":"..."}],"conclusion":"...","mots_cles":["..."]})";
    case FeatureType::QCM:
        return QString(R"(Generate exactly %1 MCQ questions at %2 difficulty level. JSON only:
{"titre":"...","difficulte":"%2","questions":[{"id":1,"question":"...","options":["A. ...","B. ...","C. ...","D. ..."],"reponse_correcte":0,"explication":"..."}]})").arg(questionCount).arg(m_difficulty);
    case FeatureType::ExamChrono:
        return QString(R"(Create a %1-minute exam with %2 questions total. JSON only:
{"titre":"...","duree_minutes":%1,"instructions":"...","sections":[
{"nom":"QCM","points_total":10,"questions":[{"id":1,"type":"qcm","question":"...","options":["A. ...","B. ...","C. ...","D. ..."],"reponse_correcte":0,"points":1,"explication":"..."}]},
{"nom":"Vrai/Faux","points_total":5,"questions":[{"id":11,"type":"vrai_faux","question":"...","reponse_correcte":true,"points":1,"explication":"..."}]},
{"nom":"Ouvertes","points_total":5,"questions":[{"id":16,"type":"ouverte","question":"...","reponse_modele":"...","points":2}]}
]})").arg(examMinutes).arg(questionCount);
    case FeatureType::Flashcards:
        return QString(R"(Generate %1 flashcards. JSON only:
{"titre":"...","cartes":[{"id":1,"recto":"...","verso":"...","categorie":"..."}]})").arg(questionCount);
    case FeatureType::PointsCles:
        return R"(Extract key points. JSON only:
{"titre":"...","points":[{"numero":1,"titre":"...","description":"...","importance":"haute"}],"takeaway":"..."})";
    case FeatureType::Glossaire:
        return R"(Create a glossary. JSON only:
{"titre":"...","termes":[{"terme":"...","definition":"...","contexte":"..."}]})";
    case FeatureType::ConceptTree:
        return R"(Create a compact concept tree (MAX 3 levels, MAX 4 children per node). JSON only:
{"titre":"Topic","racine":{"label":"Main Topic","detail":"1 sentence","enfants":[{"label":"Concept A","detail":"brief","enfants":[{"label":"Sub A1","detail":"brief","enfants":[]},{"label":"Sub A2","detail":"brief","enfants":[]}]},{"label":"Concept B","detail":"brief","enfants":[{"label":"Sub B1","detail":"brief","enfants":[]}]},{"label":"Concept C","detail":"brief","enfants":[]}]}})";
    }
    return {};
}

void ApiHandler::sendChatMessage(const QString& documentText, const QVector<ChatMessage>& history,
                                  const QString& newMessage)
{
    if (m_apiKey.isEmpty()) { emit chatErrorOccurred("Clé API manquante."); return; }
    if (newMessage.trimmed().isEmpty()) return;
    QString langStr = (m_language=="en")?"English":(m_language=="ar")?"Arabic":"French";
    QString docText = documentText;
    if (docText.length() > 20000) docText = docText.left(20000)+"\n[Tronqué.]";
    QJsonArray messages;
    QJsonObject sys; sys["role"]="system";
    sys["content"]="You are a helpful study assistant. Answer ONLY using the document below. "
                   "Respond in "+langStr+". Be concise.\n\nDocument:\n---\n"+docText+"\n---";
    messages.append(sys);
    for (const auto& m : history) {
        QJsonObject o; o["role"]=m.role; o["content"]=m.content; messages.append(o);
    }
    QJsonObject user; user["role"]="user"; user["content"]=newMessage;
    messages.append(user);
    QJsonObject body;
    body["model"]="llama-3.3-70b-versatile";
    body["messages"]=messages; body["max_tokens"]=2048; body["temperature"]=0.4;
    QUrl qurl("https://api.groq.com/openai/v1/chat/completions");
    QNetworkRequest req(qurl);
    req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    req.setRawHeader("Authorization",("Bearer "+m_apiKey).toUtf8());
    QNetworkReply* reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply,&QNetworkReply::finished,this,[this,reply](){onChatReplyFinished(reply);});
}

void ApiHandler::onChatReplyFinished(QNetworkReply* reply) {
    reply->deleteLater();
    QByteArray raw = reply->readAll();
    if (reply->error()!=QNetworkReply::NoError) {
        emit chatErrorOccurred(QString("Erreur: %1\n%2").arg(reply->errorString(),QString::fromUtf8(raw).left(300)));
        return;
    }
    QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (doc.isNull()) { emit chatErrorOccurred("Réponse invalide."); return; }
    QJsonObject err = doc.object()["error"].toObject();
    if (!err.isEmpty()) { emit chatErrorOccurred("Erreur Groq: "+err["message"].toString()); return; }
    QJsonArray choices = doc.object()["choices"].toArray();
    if (choices.isEmpty()) { emit chatErrorOccurred("Réponse vide."); return; }
    emit chatReplyReady(choices.first().toObject()["message"].toObject()["content"].toString().trimmed());
}
