package vn.andy.smarthome;

import java.text.Normalizer;
import java.util.Locale;
import java.util.ArrayList;
import java.util.List;
import java.util.Arrays;

final class VoiceCommands {
    enum Cmd {
        FAN1_ON("Bật quạt 1", "[data-dev='fan1'][data-state='on']"),
        FAN1_OFF("Tắt quạt 1", "[data-dev='fan1'][data-state='off']"),
        FAN2_ON("Bật quạt 2", "[data-dev='fan2'][data-state='on']"),
        FAN2_OFF("Tắt quạt 2", "[data-dev='fan2'][data-state='off']"),
        PUMP_ON("Bật máy bơm mô hình", "[data-dev='pump'][data-state='on']"),
        PUMP_OFF("Tắt máy bơm", "[data-dev='pump'][data-state='off']"),
        DOOR_OPEN("Mở cửa mô hình", "#dooropen"),
        DOOR_CLOSE("Đóng cửa mô hình", "#doorclose"),
        ALL_OFF("Tắt tất cả tải (2 quạt và bơm)", "#off"),
        BEEP("Thử còi 2 giây", "#beeptest");

        final String label, selector;
        Cmd(String label,String selector){this.label=label;this.selector=selector;}
    }

    static Cmd parse(String input) {
        if(input==null||input.length()>160)return null;
        String s=Normalizer.normalize(input.toLowerCase(Locale.ROOT),Normalizer.Form.NFD)
            .replaceAll("\\p{M}+","").replace('đ','d').trim()
            .replaceAll("\\s+"," ").replaceAll("[.!?,;:]+$","").trim();
        // Strip a small number of polite wrappers; never match substrings or ignore negation.
        s=s.replaceFirst("^(?:(?:hi|hey) andy|andy)[ ,:]+","")
            .replaceFirst("^(?:hay|lam on) ","");
        for(int i=0;i<2;i++)s=s.replaceFirst(" (?:di|nhe|a|giup (?:toi|minh|tao|em)|cho (?:toi|minh|tao|em))$","");
        if(s.matches("(?:bat|mo) quat (?:(?:so|thu) )?(?:1|mot|nhat)"))return Cmd.FAN1_ON;
        if(s.matches("tat quat (?:(?:so|thu) )?(?:1|mot|nhat)"))return Cmd.FAN1_OFF;
        if(s.matches("(?:bat|mo) quat (?:(?:so|thu) )?(?:2|hai)"))return Cmd.FAN2_ON;
        if(s.matches("tat quat (?:(?:so|thu) )?(?:2|hai)"))return Cmd.FAN2_OFF;
        if(s.matches("(?:bat|mo|chay) (?:may )?bom(?: nuoc)?"))return Cmd.PUMP_ON;
        if(s.matches("(?:tat|dung) (?:may )?bom(?: nuoc)?"))return Cmd.PUMP_OFF;
        if(s.matches("mo cua(?: mo hinh)?"))return Cmd.DOOR_OPEN;
        if(s.matches("dong cua(?: mo hinh)?"))return Cmd.DOOR_CLOSE;
        if(s.matches("tat (?:tat ca|het)(?: (?:tai|thiet bi))?"))return Cmd.ALL_OFF;
        if(s.matches("(?:thu|test|kiem tra) coi(?: bao dong)?"))return Cmd.BEEP;
        return null;
    }
    // Parse the entire utterance before sending anything. Unknown or contradictory
    // clauses reject the entire request; never silently drop a negation.
    static List<Cmd> parseBatch(String input) {
        if(input==null || input.length()>240)return null;
        String s=Normalizer.normalize(input.toLowerCase(Locale.ROOT),Normalizer.Form.NFD)
          .replaceAll("\\p{M}+","").replace('đ','d').trim()
          .replaceAll("\\s+"," ").replaceAll("[.!?,;:]+$","").trim();
        s=s.replaceFirst("^(?:(?:hi|hey) andy|andy(?: oi)?)[ ,:]+","")
            .replaceFirst("^(?:hay|lam on) ","");
        if(s.matches(".*\\b(?:khong|dung|chua|khoi|neu|nhung|hoac|hay la)\\b.*")
           && !s.matches("dung (?:may )?bom(?: nuoc)?")) {
            // 'dung bom' is a valid stop verb; negated or conditional phrases are not.
            if(s.matches(".*\\b(?:khong|chua|khoi|neu|nhung|hoac|hay la)\\b.*")||
               s.matches(".*\\bdung (?!((?:may )?bom)(?: nuoc)?(?:$|[,; ]))[^ ]+.*"))return null;
        }
        String[] clauses=s.split("(?:\\s*[,;]\\s*(?:(?:va|voi|roi|sau do|dong thoi)\\s+)?|\\s+(?:va|voi|roi|sau do|dong thoi)\\s+)",-1);
        List<Cmd> out=new ArrayList<>();
        String previousVerb="";boolean previousFan=false;
        for(String c:clauses){
            c=c.trim().replaceFirst("^(?:hay|lam on) ","");
            if(c.isEmpty())return null;
            for(int i=0;i<2;i++)c=c.replaceFirst(" (?:di|nhe|a|giup (?:toi|minh|tao|em)|cho (?:toi|minh|tao|em))$","");
            if(previousFan&&!previousVerb.isEmpty()&&c.matches("(?:1|2|mot|hai|nhat)"))c="quat "+c;
            if(!previousVerb.isEmpty()&&c.matches("(?:quat (?:(?:so|thu) )?(?:1|2|mot|hai|nhat)|(?:may )?bom(?: nuoc)?)"))
                c=previousVerb+" "+c;
            if(c.matches("(?:bat|mo|tat) (?:ca )?(?:hai|2|tat ca) quat(?: gio)?") ||
               c.matches("(?:bat|mo|tat) (?:ca )?quat (?:1 va 2|mot va hai|ca hai|hai cai)")){
                boolean on=!c.startsWith("tat ");
                if(!append(out,on?Cmd.FAN1_ON:Cmd.FAN1_OFF)||!append(out,on?Cmd.FAN2_ON:Cmd.FAN2_OFF))return null;
            }else{
                Cmd cmd=parse(c);
                if(cmd==null||!append(out,cmd))return null;
            }
            previousVerb=c.startsWith("bat ")?"bat":c.startsWith("tat ")?"tat":"";
            previousFan=c.matches(".*\\bquat\\b.*");
        }
        return out.isEmpty()?null:out;
    }
    private static boolean relayOn(Cmd c){return c==Cmd.FAN1_ON||c==Cmd.FAN2_ON||c==Cmd.PUMP_ON;}
    private static int target(Cmd c){
        switch(c){case FAN1_ON:case FAN1_OFF:return 1;case FAN2_ON:case FAN2_OFF:return 2;
        case PUMP_ON:case PUMP_OFF:return 3;case DOOR_OPEN:case DOOR_CLOSE:return 4;
        case ALL_OFF:return 5;case BEEP:return 6;default:return 0;}
    }
    private static boolean append(List<Cmd> out,Cmd c){
        if(out.contains(c))return true;
        for(Cmd old:out)if(target(old)==target(c)||(old==Cmd.ALL_OFF&&relayOn(c))||(c==Cmd.ALL_OFF&&relayOn(old)))return false;
        if(out.size()>=6)return false;
        out.add(c);return true;
    }
    private static void batch(String phrase,Cmd... expected){
        List<Cmd> actual=parseBatch(phrase);
        if(expected.length==0?actual!=null:!Arrays.asList(expected).equals(actual))
            throw new AssertionError("Batch: "+phrase+" got="+actual);
    }
    private static void check(String phrase,Cmd expected){
        Cmd actual=parse(phrase);
        if(actual!=expected)throw new AssertionError("Input: "+phrase+" expected="+expected+" actual="+actual);
    }
    // Host JVM test, run by the APK build before compilation against Android.
    public static void main(String[] args){
        check("Bật quạt số một",Cmd.FAN1_ON);
        check("tắt quạt 1",Cmd.FAN1_OFF);
        check("Hi Andy, hãy mở quạt thứ hai nhé!",Cmd.FAN2_ON);
        check("Tắt quạt số 2 giúp tôi",Cmd.FAN2_OFF);
        check("Bật máy bơm nước",Cmd.PUMP_ON);
        check("dừng bơm",Cmd.PUMP_OFF);
        check("Mở cửa mô hình",Cmd.DOOR_OPEN);
        check("đóng cửa đi",Cmd.DOOR_CLOSE);
        check("tắt hết thiết bị",Cmd.ALL_OFF);
        check("thử còi báo động",Cmd.BEEP);
        check("không bật máy bơm",null);
        check("đừng mở cửa",null);
        check("bật quạt",null);
        check("bật quạt một và quạt hai",null);
        check("bật quạt 1 nhưng tắt quạt 2",null);
        check("mở cửa không",null);
        check("mở cửa';alert(1)//",null);
        check("cấp quyền servo",null);
        check("cho phép bơm tự động",null);
        check("tắt báo cháy",null);
        check("",null);
        check(null,null);
        batch("Andy ơi, bật hai quạt, mở cửa và tắt máy bơm.",Cmd.FAN1_ON,Cmd.FAN2_ON,Cmd.DOOR_OPEN,Cmd.PUMP_OFF);
        batch("Bật quạt 1 và quạt 2",Cmd.FAN1_ON,Cmd.FAN2_ON);
        batch("Bật quạt 1 và 2",Cmd.FAN1_ON,Cmd.FAN2_ON);
        batch("Tắt cả hai quạt rồi đóng cửa",Cmd.FAN1_OFF,Cmd.FAN2_OFF,Cmd.DOOR_CLOSE);
        batch("Bật quạt 1, tắt máy bơm và mở cửa",Cmd.FAN1_ON,Cmd.PUMP_OFF,Cmd.DOOR_OPEN);
        batch("Bật quạt 1 và không mở cửa");
        batch("Bật quạt 1 và đừng mở cửa");
        batch("Bật quạt 1 hoặc bật quạt 2");
        batch("Bật quạt 1 rồi tắt quạt 1");
        batch("Bật quạt 1 rồi tắt hết thiết bị");
        batch("Bật quạt 1 rồi uống nước");
        batch("Mở cửa rồi đóng cửa");
        batch("Bật quạt 1 và bật quạt 1",Cmd.FAN1_ON);
        batch("Dừng bơm và đóng cửa",Cmd.PUMP_OFF,Cmd.DOOR_CLOSE);
        batch("Hi Andy, hãy mở quạt thứ hai nhé!",Cmd.FAN2_ON);
        System.out.println("PASS: 22 single and 15 compound Vietnamese voice tests");
    }
}
